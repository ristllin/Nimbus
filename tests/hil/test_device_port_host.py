"""The kit's console on the Nimbus Classic across a board restart (lane E2-Z60 item 1).

Board session thirteen measured it: opening the S3's USB serial with DTR and RTS both cleared reset the chip
(rst:0x15 USB_UART_CHIP_RESET, a new boot each time), and opening it with DTR held while RTS is cleared, then
dropping DTR, did not. So every console open was a reset, and the reopen after a restart reset the board again
before the liveness probe could hear it. The port is found by the board's MAC every time it is opened.
"""

from __future__ import annotations

import types

import pytest

import device as device_mod
from device import Device, DeviceLostError

pytestmark = pytest.mark.host


class RecordingSerial:
    """Records the control lines as pyserial would apply them: while closed a setter only stores the value;
    open() applies DTR then RTS (pyserial's order); a setter on an open port applies at once."""

    log: list = []

    def __init__(self):
        self.port = None
        self.baudrate = None
        self.timeout = None
        self._dtr = True
        self._rts = True
        self.is_open = False

    def _apply(self, what):
        RecordingSerial.log.append((what, self._dtr, self._rts))

    @property
    def dtr(self):
        return self._dtr

    @dtr.setter
    def dtr(self, v):
        self._dtr = v
        if self.is_open:
            self._apply("dtr")

    @property
    def rts(self):
        return self._rts

    @rts.setter
    def rts(self, v):
        self._rts = v
        if self.is_open:
            self._apply("rts")

    def open(self):
        # the OS asserts both lines on open, then pyserial applies the stored DTR, then RTS
        stored = (self._dtr, self._rts)
        self.is_open = True
        self._dtr, self._rts = True, True
        RecordingSerial.log.append(("open", True, True))
        self._dtr = stored[0]
        self._apply("dtr")
        self._rts = stored[1]
        self._apply("rts")

    def close(self):
        self.is_open = False


def test_opening_the_console_never_holds_rts_with_dtr_dropped(monkeypatch):
    RecordingSerial.log = []
    # the module's own stand-in for pyserial: the same with and without pyserial installed (CI installs only pytest)
    monkeypatch.setattr(device_mod, "serial", types.SimpleNamespace(Serial=RecordingSerial))
    monkeypatch.setattr(device_mod.port_guard, "check_port", lambda port, tool: None)
    ser = Device._open_quiet("/dev/cu.fake", 115200)
    states = [(dtr, rts) for what, dtr, rts in RecordingSerial.log if what != "open"]
    # (DTR low, RTS high) is the USB-serial-JTAG's reset: it must never be applied
    assert (False, True) not in states, RecordingSerial.log
    assert (ser.dtr, ser.rts) == (False, False)


def test_the_port_is_found_by_mac_on_every_reopen(monkeypatch):
    monkeypatch.setenv("NIMBUS_HIL_TARGET_SERIAL", "44:1B:F6:8C:B7:94")
    seen = iter([None, "/dev/cu.usbmodem3101"])
    monkeypatch.setattr(device_mod.port_guard, "port_for_mac", lambda mac, tool="": next(seen))
    opened = []

    class Ser:
        def close(self):
            pass

    monkeypatch.setattr(Device, "_open_quiet", staticmethod(lambda port, baud: opened.append(port) or Ser()))
    monkeypatch.setattr(Device, "_link_alive", lambda self, window: True)
    monkeypatch.setattr(device_mod.time, "sleep", lambda s: None)
    d = Device(port="/dev/cu.usbmodem2101")
    with pytest.raises(DeviceLostError):
        d._resolve_port()
    d.reopen_after_reenumerate(drain_boot=False)
    assert opened == ["/dev/cu.usbmodem3101"]
    assert d.port == "/dev/cu.usbmodem3101"


class RebootingSerial:
    """A console whose handle survives the board's restart (measured on the Nimbus Classic): PING answers PONG;
    after REBOOT the same handle carries the next boot's lines, the reset marker first."""

    def __init__(self):
        self.queue = []

    def write(self, data):
        if data.strip() == b"PING":
            self.queue.append(b"PONG\n")
        elif data.strip() == b"REBOOT":
            self.queue += [b"restart: card closed and idle\n", b"rst:0xc (RTC_SW_CPU_RST),boot:0x8\n", b"READY\n"]

    def flush(self):
        pass

    def readline(self):
        return self.queue.pop(0) if self.queue else b""

    def close(self):
        pass


def test_a_restart_keeps_the_open_handle_and_its_reset_marker(monkeypatch):
    d = Device.__new__(Device)
    d._ser = RebootingSerial()
    d._pushback = []
    d._transcript = []
    d.lan_only = False
    d._pinned_port = d.port = "/dev/cu.usbmodem2101"
    d.reset_settle = 0.0
    d.enumerate_timeout = 1.0
    reopened = []
    monkeypatch.setattr(Device, "reopen_after_reenumerate", lambda self, drain_boot=True: reopened.append(1) or self)
    d.reset()
    assert reopened == []
    seen = [d._readline(__import__("time").time() + 1.0) for _ in range(3)]
    assert any(line and line.startswith("rst:") for line in seen), seen
