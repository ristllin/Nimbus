"""Notifier mode boots and stays up (lane E2-H3, the N1 finding of 15 Dec 2026).

On test-e2 of 9786eef8a every boot in Notifier mode panicked about 2 s after start ("Stack canary watchpoint
triggered (ipc0)": the Bluetooth controller's interrupt allocation ran on core 0's IPC task, a 1,024 B stack, and
overflowed it), so a device switched to Notifier mode restarted every two seconds and never came up. No leg of the
ordinary selection booted Notifier mode without a Bluetooth host, so it went unseen.

The leg: MODE 0, the device must boot and stay up 30 s with no panic and answer the console in Notifier mode; then
MODE 1, back in Orchestrator mode. It needs no Bluetooth host. A soft restart in Notifier mode can leave the board's
USB serial endpoint silent, so after each mode switch the leg resets the board's USB bus (by its serial, the kit's
targeted reset) and opens the console again.

The finally ALWAYS asks for MODE 1. A device in a panic loop does not take it (its boot console answers PING only):
the leg then fails with the cable recovery spelled out, never leaving that state unnamed.
"""

from __future__ import annotations

import os
import re
import time

import pytest

from device import DeviceError

pytestmark = [pytest.mark.hil]

WATCH_S = 30.0
PANIC_RE = re.compile(r"Guru Meditation|Stack canary watchpoint|panic'ed|reason=crash")
RECOVERY = (
    "the device is in Notifier mode and does not take MODE 1 (a panic loop answers PING only). Cable recovery: "
    "flash an image that boots Notifier mode (for example the test build of v5.2.1, or test-e2 of 63c292137 on the "
    "engine-2 line) by cable without an erase, send "
    "MODE 1 on its console, then flash the image under test again"
)


def _reattach(device) -> None:
    """Across a mode switch's restart: the USB bus reset by the board's own serial, then the console again."""
    time.sleep(4.0)
    device.bus_reset(target_serial=os.environ.get("NIMBUS_HIL_TARGET_SERIAL") or None)
    time.sleep(2.0)
    device.reopen_after_reenumerate(drain_boot=False)


def _watch(device, seconds: float) -> list:
    lines, end = [], time.time() + seconds
    while time.time() < end:
        try:
            ln = device._readline(time.time() + 0.5)
        except DeviceError:
            lines.append("== console lost")
            try:
                _reattach(device)
            except DeviceError:
                pass
            continue
        if ln:
            lines.append(ln)
    return lines


def _mode_of(device):
    try:
        return int(device.status(timeout=4.0).group("mode"))
    except Exception:  # noqa: BLE001 - no STATUS answer: the caller says what that means
        return None


def test_notifier_mode_boots_and_stays_up(device):
    start = _mode_of(device)
    assert start is not None, "the console gave no STATUS before the leg"
    lines: list = []
    try:
        device.send("MODE 0")
        _reattach(device)
        lines = _watch(device, WATCH_S)
        panics = [ln for ln in lines if PANIC_RE.search(ln)]
        assert not panics, f"Notifier mode panicked within {WATCH_S:.0f} s: {panics[:3]}"
        assert device.ping(timeout=3.0), "the console did not answer PING in Notifier mode"
        assert _mode_of(device) == 0, "STATUS does not read mode=0 after MODE 0"
    finally:
        device.send("MODE 1")
        try:
            _reattach(device)
            device.wait_console_ready(30.0)
        except DeviceError:
            pass
        back = _mode_of(device)
        if back != 1:
            pytest.fail(f"MODE 1 not restored (STATUS mode={back}): {RECOVERY}")
