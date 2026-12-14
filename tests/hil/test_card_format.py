"""Format card on a real card (lane E2-F1, rulings 207 and 208) - DESTRUCTIVE: it erases the whole SD card.

Marked ``destructive`` ONLY (never ``hil`` or ``net``: the gate's ``-m hil`` and ``-m "net and not manual"`` steps
must never select it; tests/hil/test_destructive_marks_host.py holds that for the whole suite). It runs only with
``-m destructive --allow-hardware``, on a test image (MAC?, WEBTOK?, STATUS, CARD?, ASK?, CARDMBRSTART, FAULT are test-console commands),
with Wi-Fi up, and it BINDS THE BOARD before anything is sent: NIMBUS_HIL_TARGET_SERIAL (the board's USB serial, its
MAC) is required; the board's MAC is read over that serial link, its IP and token too (never from the environment),
and /api/state's MAC must be the same board, or the leg refuses.

The legs:
* sector 0 fails once (FAULT sd mbr once: the partition table, written last, fails on try 1): try 2 repairs it,
  "formatted", the card mounts, and a seeded marker file and memory are gone across two restarts;
* sector 0 fails always, with the old partition table first pointed at 64 (CARDMBRSTART 64, the bench's case of
  ruling 207): every try leaves a real half-made volume; "failed", a restart, the card does not mount, and
  the boot line, the page's note and the route's answer are the ones for a card that does not open. The bench card
  is then recovered with the recovery sketch, by hand (the procedure is printed: open the serial port BEFORE the
  sketch's reset so every line it prints is kept);
* every try refused at the gate (FAULT sd on): bookkeeping only, the card is not written: "failed" (the device cannot
  know nothing was written), a restart, and the seeded marker is still there.
Each leg restores the fault seams in a finally (FAULT clear).
"""

from __future__ import annotations

import os
import re
import time

import pytest

try:  # keep `pytest --collect-only` clean on a host without requests
    import requests
except ImportError:  # pragma: no cover
    requests = None

pytestmark = pytest.mark.destructive

FORMAT_LINE = re.compile(r"SD FORMAT -> (\S+); (\d+) tries reached the card in (\d+) ms")
MARKER = b"E2-F1 marker: this file must not survive a format"


def _norm(mac: str) -> str:
    return mac.strip().upper().replace("-", ":")


class Target:
    """The board on the serial line and its web surface, proven to be the same board."""

    def __init__(self, device):
        self.device = device
        want = os.environ.get("NIMBUS_HIL_TARGET_SERIAL", "")
        if not want:
            pytest.skip("NIMBUS_HIL_TARGET_SERIAL (the board's USB serial) is required for a destructive leg")
        mac = device.cmd_re("MAC?", r"MAC ([0-9A-Fa-f:]{17})", timeout=5).group(1)
        if _norm(mac) != _norm(want):
            pytest.fail(f"the serial board's MAC {mac} is not NIMBUS_HIL_TARGET_SERIAL {want}: refusing")
        self.mac = _norm(mac)
        self.ip = device.cmd_re("STATUS", r"STATUS .*?ip=(\d+\.\d+\.\d+\.\d+)", timeout=5).group(1)
        self.tok = device.cmd_re("WEBTOK?", r"WEBTOK (\S+)", timeout=5).group(1)
        self.bind()

    def bind(self) -> None:
        state = self.state()
        if _norm(state.get("mac", "")) != self.mac:
            pytest.fail(f"/api/state at {self.ip} answers for {state.get('mac')!r}, not the serial board {self.mac}")

    def _hdr(self) -> dict:
        return {"X-Nimbus-Token": self.tok}

    def state(self, wait: float = 60.0) -> dict:
        deadline = time.time() + wait
        while True:
            try:
                r = requests.get(f"http://{self.ip}/api/state", headers=self._hdr(), timeout=8)
                if r.status_code == 200:
                    return r.json()
            except requests.RequestException:
                pass
            if time.time() > deadline:
                raise AssertionError(f"/api/state at {self.ip} did not answer within {wait:.0f} s")
            time.sleep(2)

    def post_format(self) -> requests.Response:
        self.bind()  # the same board, right before the erase
        return requests.post(
            f"http://{self.ip}/api/sdformat", data={"confirm": "FORMAT CARD"}, headers=self._hdr(), timeout=10
        )

    def format_and_restart(self) -> "tuple[str, int, int]":
        r = self.post_format()
        assert r.status_code == 200, f"/api/sdformat -> {r.status_code} {r.text}"
        m = self.device.expect_re(FORMAT_LINE.pattern, timeout=600)  # up to three tries on a large card
        self.device.wait_reboot(timeout=60)
        self.ip = self.device.cmd_re("STATUS", r"STATUS .*?ip=(\d+\.\d+\.\d+\.\d+)", timeout=30).group(1)
        self.bind()
        return m.group(1), int(m.group(2)), int(m.group(3))

    def mounted(self) -> bool:
        return self.device.cmd_re("CARD?", r"CARD state=\S+ .*havesd=(\d)", timeout=8).group(1) == "1"

    def seed(self) -> None:
        r = requests.post(
            f"http://{self.ip}/api/files/upload?project=e2f1&name=marker.txt",
            files={"file": ("marker.txt", MARKER)},
            headers=self._hdr(),
            timeout=20,
        )
        assert r.status_code == 200, f"upload -> {r.status_code} {r.text}"
        payload = {
            "kind": "vectors",
            "dryRun": False,
            "count": 1,
            "entries": [{"id": "e2f1-marker", "content": "E2-F1 marker memory", "importance": 0.5}],
        }
        r = requests.post(f"http://{self.ip}/api/mem/import", json=payload, headers=self._hdr(), timeout=20)
        assert r.status_code == 200, f"memory import -> {r.status_code} {r.text}"
        assert self.has_marker(), "the seeded marker file is not listed"
        assert self.has_memory(), "the seeded memory is not found"

    def has_marker(self) -> bool:
        r = requests.get(f"http://{self.ip}/api/files/list?project=e2f1", headers=self._hdr(), timeout=10)
        return r.status_code == 200 and "marker.txt" in r.text

    def has_memory(self) -> bool:
        r = requests.get(f"http://{self.ip}/api/mem/vector?query=E2-F1+marker&limit=5", headers=self._hdr(), timeout=10)
        return r.status_code == 200 and "e2f1-marker" in r.text

    def screen(self) -> str:
        return self.device.cmd_re("ASK?", r"ASK (.*)", timeout=5).group(1)


@pytest.fixture
def target(device):
    if requests is None:
        pytest.skip("requests not installed")
    t = Target(device)
    try:
        yield t
    finally:
        try:
            device.cmd("FAULT clear", "FAULT", timeout=5)
        except Exception:  # noqa: BLE001 - the board may be restarting; a restart clears every seam anyway
            pass


def test_sector0_failing_once_is_repaired_by_the_second_try(target):
    target.seed()
    target.device.cmd("FAULT sd mbr once", "FAULT sd=mbr once", timeout=5)
    end, tries, ms = target.format_and_restart()
    assert (end, tries) == ("formatted", 2), f"format ended {end} after {tries} tries that reached the card"
    print(f"two tries took {ms} ms (the loop is off its 8,000 ms watchdog for the format)")
    for restart in range(2):
        assert target.mounted(), f"the card did not mount (restart {restart + 1})"
        files = target.state().get("files", {})
        assert not target.has_marker(), "the marker file survived the format"
        assert not target.has_memory(), "the memory survived the format"
        if restart == 0:
            assert files.get("format") == "formatted" and files.get("formatMounted") is True, files
            target.device.reboot_and_confirm()
        else:
            assert "format" not in files, f"files.format outlived its boot: {files}"


def test_sector0_failing_always_leaves_a_card_that_does_not_open_and_says_so(target):
    """The bench's case of ruling 207: the old partition table points at 64, the format writes its boot sector at 63
    and its FSInfo at 64, and the table's own write (sector 0, last) fails every time, so the old table is left
    pointing at the new FSInfo: the card does not open (FatFs 13)."""
    m = target.device.cmd_re("CARDMBRSTART 64", r"CARDMBRSTART old=(\d+) new=64 write=(\d+)", timeout=8)
    assert m.group(2) == "0", f"the partition table's start was not set: {m.group(0)}"
    formatted = False
    try:
        target.device.cmd("FAULT sd mbr always", "FAULT sd=mbr always", timeout=5)
        formatted = True
        end, tries, _ = target.format_and_restart()
    finally:
        if not formatted:  # the table points at 64 over a volume at its old start: put it back
            target.device.cmd(f"CARDMBRSTART {m.group(1)}", "CARDMBRSTART", timeout=8)
    assert end == "failed" and 1 <= tries <= 3, f"format ended {end} after {tries} tries"
    assert not target.mounted(), "the half-made card mounted; the seam did not leave the old partition table"
    files = target.state().get("files", {})
    assert files.get("format") == "failed" and files.get("formatMounted") is False, files
    assert "does not open" in files.get("formatNote", ""), files
    assert "does not open" in target.screen(), "the boot line is not the one for a card that does not open"
    r = target.post_format()
    assert r.status_code == 409 and r.json().get("refused") == "does-not-open", f"{r.status_code} {r.text}"
    print(
        "RECOVER THE BENCH CARD NOW: open the serial capture first, then flash the recovery sketch (its "
        "format_if_empty mount repairs the card), keep every line it prints, then flash the test image back."
    )


def test_every_try_refused_at_the_gate_writes_nothing(target):
    """Bookkeeping only: FAULT sd on refuses every card call at the gate, so no try reaches the card's sectors."""
    target.seed()
    target.device.cmd("FAULT sd on", "FAULT", timeout=5)
    end, tries, _ = target.format_and_restart()
    assert end == "failed", f"format ended {end} after {tries} tries"
    assert target.mounted(), "the card did not mount, though nothing was written"
    files = target.state().get("files", {})
    assert files.get("format") == "failed" and files.get("formatMounted") is True, files
    assert target.has_marker(), "the marker is gone, though every call was refused"
