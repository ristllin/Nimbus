"""Format card on a real card (lane E2-F1, ruling 207) - DESTRUCTIVE: it erases the whole SD card.

Runs only with ``-m destructive --allow-hardware`` (never in the ordinary selection), on a test image (``CARD?`` and
``FAULT sd on`` are test-console commands) with Wi-Fi up for the web route:

* a format that works: the device restarts, the card mounts with an empty store, the page's state says
  ``formatted``, and the card still mounts after one more restart;
* a format forced to fail (``FAULT sd on``: every card call refused, no card pulled): every try fails, the device
  restarts anyway (the card is treated as altered), the state says ``failed``, and the next format repairs it.
"""

from __future__ import annotations

import re
import time

import pytest

from test_l4_network import lan_ip_or_skip
from test_l9_resilience import _webtok

try:  # keep `pytest --collect-only` clean on a host without requests
    import requests
except ImportError:  # pragma: no cover
    requests = None

pytestmark = [pytest.mark.destructive, pytest.mark.net]

FORMAT_LINE = re.compile(r"SD FORMAT -> (\S+) after (\d+) tries in (\d+) ms; restarting")


def _post_format(ip: str, tok: str) -> None:
    r = requests.post(
        f"http://{ip}/api/sdformat", data={"confirm": "FORMAT CARD"}, headers={"X-Nimbus-Token": tok}, timeout=10
    )
    assert r.status_code == 200, f"/api/sdformat -> {r.status_code} {r.text}"


def _files(ip: str, tok: str) -> dict:
    deadline = time.time() + 60
    while time.time() < deadline:
        try:
            r = requests.get(f"http://{ip}/api/state", headers={"X-Nimbus-Token": tok}, timeout=8)
            if r.status_code == 200:
                return r.json().get("files", {})
        except requests.RequestException:
            pass
        time.sleep(2)
    raise AssertionError("/api/state did not answer within 60 s of the restart")


def _format_and_restart(device, ip: str, tok: str) -> "tuple[str, int, int]":
    _post_format(ip, tok)
    m = device.expect_re(FORMAT_LINE.pattern, timeout=120)  # the tries, then the line before the restart
    device.wait_reboot(timeout=60)
    return m.group(1), int(m.group(2)), int(m.group(3))


def _card_mounted(device) -> bool:
    return device.cmd_re("CARD?", r"CARD state=\S+ .*havesd=(\d)", timeout=8).group(1) == "1"


@pytest.fixture
def lan(device, net, secrets, require_secret):
    if requests is None:
        pytest.skip("requests not installed")
    ip = lan_ip_or_skip(device, net, secrets, require_secret)
    return ip, _webtok(device)


def test_a_format_mounts_an_empty_card_across_restarts(device, lan):
    ip, tok = lan
    end, tries, ms = _format_and_restart(device, ip, tok)
    assert (end, tries) == ("formatted", 1), f"format ended {end} after {tries} tries"
    assert _card_mounted(device), "the card did not mount after the format's restart"
    files = _files(ip, tok)
    assert files.get("format") == "formatted" and files.get("count") == 0, files
    print(f"format took {ms} ms (the loop watchdog is 8000 ms; the loop is off it for the format)")
    device.reboot_and_confirm()
    assert _card_mounted(device), "the card did not mount after a second restart"
    assert _files(ip, tok).get("count") == 0


def test_a_forced_failure_restarts_says_failed_and_the_next_format_repairs(device, lan):
    ip, tok = lan
    device.cmd("FAULT sd on", "FAULT", timeout=5)
    end, tries, _ = _format_and_restart(device, ip, tok)
    assert (end, tries) == ("failed", 3), f"forced failure ended {end} after {tries} tries"
    assert _files(ip, tok).get("format") == "failed"
    end, tries, _ = _format_and_restart(device, ip, tok)  # the restart cleared the fault
    assert end == "formatted", f"the repairing format ended {end}"
    assert _card_mounted(device)
    assert _files(ip, tok).get("format") == "formatted"
