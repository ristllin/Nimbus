"""The Bluetooth fixture is started only when the device advertises (lane E2-Z60 item 3).

Board session twelve: pytest died ("Fatal Python error: Aborted") in the nsn fixture's teardown, the host's
Bluetooth stack aborting inside BleTransport.close(). The transport starts scanning in a background thread as soon as
it is built, and on engine 2 the device is in orchestrator mode with Bluetooth off (BLE? enabled=0), so no nsn test
can pass there: the fixture now skips, with its reason, before the transport is built.
"""

from __future__ import annotations

import pytest

import nsn

pytestmark = pytest.mark.host


class FakeConsole:
    def __init__(self, reply, lan_only=False):
        self.reply = reply
        self.lan_only = lan_only

    def cmd(self, line, expect, timeout=5.0):
        assert line == "BLE?"
        return self.reply


def test_bluetooth_off_on_the_device_is_a_skip_before_the_transport_starts():
    assert "Bluetooth is off" in nsn.ble_skip_reason(FakeConsole("BLE enabled=0 connected=0"), {})


def test_bluetooth_on_runs_the_leg():
    assert nsn.ble_skip_reason(FakeConsole("BLE enabled=1 connected=0"), {}) is None


def test_a_run_can_leave_bluetooth_out():
    assert "NIMBUS_HIL_NO_BLE" in nsn.ble_skip_reason(
        FakeConsole("BLE enabled=1 connected=0"), {"NIMBUS_HIL_NO_BLE": "1"}
    )


def test_a_lan_only_run_skips_it():
    assert nsn.ble_skip_reason(FakeConsole("", lan_only=True), {}) is not None
