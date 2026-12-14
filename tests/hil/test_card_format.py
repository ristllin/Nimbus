"""Format card on a real card (lane E2-F1, rulings 207, 208 and 214): these legs ERASE THE WHOLE SD CARD.

Marked ``card_erase`` ONLY: never ``hil``, ``net`` or ``destructive``, so no documented battery line selects them
(the gate's ``-m hil``, ``-m "net and not manual"`` and the factory-reset ``-m destructive`` steps;
tests/hil/test_destructive_marks_host.py holds that through pytest's own collection). pytest.ini deselects
``card_erase`` by default. They run only with ``-m card_erase --allow-hardware`` AND NIMBUS_HIL_FORMAT_CARD set to
the MAC of the board whose card may be erased: the MAC is read over the serial port the run opened (MAC?), and a
different board, or no setting, refuses before anything is sent. The board's IP and token are read over that link
too (never from the environment), and /api/state's MAC must be the same board, before every request and after every
restart. A test image is needed (MAC?, WEBTOK?, STATUS, CARD?, ASK?, CARDMBRSTART, FAULT are test-console
commands), with Wi-Fi up.

The legs, in this order (the last one leaves the card unopenable on purpose):
* sector 0 fails once (FAULT sd mbr once: the partition table, written last, fails on try 1): try 2 repairs it,
  "formatted", the card mounts, and a seeded marker file and memory are gone across two restarts;
* every card call refused (FAULT sd on): each try the gate admits fails on its first call (the latch may close and
  stop the retries), so the format ends "failed"; the device cannot know nothing was written, so its note says the
  card may have changed and to check its files; the seeded marker is still there;
* sector 0 fails always, with the old partition table first pointed at 64 (CARDMBRSTART 64, the bench's case of
  ruling 207): every try leaves a real half-made volume; "failed" after three tries, a restart, the card does not
  mount, and the boot line, the page's note and the route's answer are the ones for a card that does not open.
  The table is put back in the leg's finally when the format's start line was not seen. The recovery step is printed
  on pass and on fail.
Each leg restores the fault seams in a finally (FAULT clear).
"""

from __future__ import annotations

import os
import re
import time
import warnings

import pytest

try:  # keep `pytest --collect-only` clean on a host without requests
    import requests
except ImportError:  # pragma: no cover
    requests = None

pytestmark = pytest.mark.card_erase

START_LINE = "SD FORMAT -> reformat whole card + restart"
FORMAT_LINE = re.compile(r"SD FORMAT -> (\S+); (\d+) tries started in (\d+) ms")
MARKER = b"E2-F1 marker: this file must not survive a format"
# The device's words (lib/core/include/nimbus/sys/card_format.h cardFormatScreenLine), byte for byte.
DOES_NOT_OPEN_LINE = "Couldn't format: the SD card does not open. Format it on a computer."
RECOVERY = (
    "RECOVER THE BENCH CARD: open the serial capture first, then flash the recovery sketch (its format_if_empty "
    "mount repairs the card), keep every line it prints, then flash the test image back."
)


def _norm(mac: str) -> str:
    return mac.strip().upper().replace("-", ":")


def _ok_json(r, what: str) -> dict:
    """The answer of a read that must have read the store: a 200 with no error field, or the leg fails."""
    assert r.status_code == 200, f"{what} -> {r.status_code} {r.text[:200]}"
    body = r.json()
    assert "error" not in body, f"{what} answered an error: {body.get('error')}"
    return body


class Target:
    """The board on the serial line and its web surface, proven to be the same board."""

    def __init__(self, device):
        self.device = device
        want = os.environ.get("NIMBUS_HIL_FORMAT_CARD", "")
        if not want:
            pytest.skip("NIMBUS_HIL_FORMAT_CARD (the MAC of the board whose SD card may be erased) is not set")
        mac = device.cmd_re("MAC?", r"MAC ([0-9A-Fa-f:]{17})", timeout=5).group(1)
        if _norm(mac) != _norm(want):
            pytest.fail(f"the board on the serial port has MAC {mac}, not NIMBUS_HIL_FORMAT_CARD {want}: refusing")
        self.mac = _norm(mac)
        self.tok = device.cmd_re("WEBTOK?", r"WEBTOK (\S+)", timeout=5).group(1)
        self.rebind()

    def rebind(self, timeout: float = 5.0) -> None:
        """The IP read again over the serial link, and /api/state proven to be this board."""
        self.ip = self.device.cmd_re("STATUS", r"STATUS .*?ip=(\d+\.\d+\.\d+\.\d+)", timeout=timeout).group(1)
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

    def format_and_restart(self, started=None) -> "tuple[str, int, int]":
        """The format through the route: a 200, the start line, the end line, the restart. `started()` runs once the
        device printed the start line (the format is past its refusals and owns the card)."""
        r = self.post_format()
        assert r.status_code == 200, f"/api/sdformat -> {r.status_code} {r.text}"
        self.device.expect(START_LINE, timeout=30)
        if started:
            started()
        m = self.device.expect_re(FORMAT_LINE.pattern, timeout=600)  # up to three tries on a large card
        self.device.wait_reboot(timeout=60)
        self.rebind(timeout=30)
        return m.group(1), int(m.group(2)), int(m.group(3))

    def restart(self) -> None:
        self.device.reboot_and_confirm()
        self.rebind(timeout=30)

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
        """Read from the card's store (a non-200, an error or no card fails the leg, never reads as 'gone')."""
        r = requests.get(f"http://{self.ip}/api/files/list?project=e2f1", headers=self._hdr(), timeout=10)
        body = _ok_json(r, "files list")
        assert body.get("present") is True, f"files list: no card store ({body})"
        return any(f.get("name") == "marker.txt" for f in body.get("files", []))

    def has_memory(self) -> bool:
        """Browsed page by page (no query: no embedding call that could fail into an empty answer)."""
        for offset in range(0, 5000, 100):
            r = requests.get(
                f"http://{self.ip}/api/mem/vector?limit=100&offset={offset}", headers=self._hdr(), timeout=15
            )
            body = _ok_json(r, "memory browse")
            assert body.get("sdMissing") is not True, f"memory browse: the card's store is missing ({body})"
            entries = body.get("entries", [])
            if any(e.get("id") == "e2f1-marker" for e in entries):
                return True
            if len(entries) < 100:
                return False
        raise AssertionError("memory browse did not end within 5,000 entries")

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
    assert (end, tries) == ("formatted", 2), f"format ended {end} after {tries} tries started"
    print(f"two tries took {ms} ms (the loop is off its 8,000 ms watchdog for the format)")
    for restart in range(2):
        assert target.mounted(), f"the card did not mount (restart {restart + 1})"
        files = target.state().get("files", {})
        assert not target.has_marker(), "the marker file survived the format"
        assert not target.has_memory(), "the memory survived the format"
        if restart == 0:
            assert files.get("format") == "formatted" and files.get("formatMounted") is True, files
            target.restart()
        else:
            assert "format" not in files, f"files.format outlived its boot: {files}"


def test_every_call_failing_ends_failed_and_writes_nothing(target):
    """Bookkeeping only: FAULT sd on fails every card call, so the try the gate admitted writes nothing."""
    target.seed()
    target.device.cmd("FAULT sd on", "FAULT", timeout=5)
    end, tries, _ = target.format_and_restart()
    assert end == "failed" and 1 <= tries <= 3, f"format ended {end} after {tries} tries started"
    assert target.mounted(), "the card did not mount, though nothing was written"
    files = target.state().get("files", {})
    assert files.get("format") == "failed" and files.get("formatMounted") is True, files
    note = files.get("formatNote", "")
    assert "may have changed" in note and "Check its files" in note, files
    assert target.has_marker(), "the marker is gone, though every call was refused"


def test_sector0_failing_always_leaves_a_card_that_does_not_open_and_says_so(target):
    """The bench's case of ruling 207: the old partition table points at 64, the format writes its boot sector at 63
    and its FSInfo at 64, and the table's own write (sector 0, last) fails every time, so the old table is left
    pointing at the new FSInfo: the card does not open (FatFs 13). Last in the file: it leaves the card unopenable."""
    m = target.device.cmd_re("CARDMBRSTART 64", r"CARDMBRSTART old=(\d+) new=64 write=(\d+)", timeout=8)
    assert m.group(2) == "0", f"the partition table's start was not set: {m.group(0)}"
    seen = {"start": False}
    try:
        target.device.cmd("FAULT sd mbr always", "FAULT sd=mbr always", timeout=5)
        end, tries, _ = target.format_and_restart(started=lambda: seen.update(start=True))
        assert (end, tries) == ("failed", 3), f"format ended {end} after {tries} tries started"
        assert not target.mounted(), "the half-made card mounted; the seam did not leave the old partition table"
        files = target.state().get("files", {})
        assert files.get("format") == "failed" and files.get("formatMounted") is False, files
        assert "does not open" in files.get("formatNote", ""), files
        assert "does not open" in target.screen(), "the boot line is not the one for a card that does not open"
        r = target.post_format()
        assert r.status_code == 409, f"{r.status_code} {r.text}"
        assert r.json() == {"error": DOES_NOT_OPEN_LINE, "refused": "does-not-open"}, r.text
    finally:
        if not seen["start"]:  # no format ran: the table points at 64 over the old volume; put it back
            target.device.cmd("FAULT clear", "FAULT", timeout=5)
            target.device.cmd(f"CARDMBRSTART {m.group(1)}", "CARDMBRSTART", timeout=8)
        else:
            warnings.warn(RECOVERY, UserWarning, stacklevel=1)
            print(RECOVERY)
