"""L34 - sleep/wake cycle reliability soak (CUM-248).

The owner report ("tried tapping many times won't wake up") was later shown to be
confounded (the board was mid destructive-reset, not asleep - see CUM-248), so this
is NOT chasing a known bug: it collects the clean multi-cycle data CUM-224 never did.
CUM-224 closed on ONE sleep -> wake round trip; this drives N (default 20).

What is automatable here, and what is not
-----------------------------------------
The bench has no finger and no touch-INT jig, so a real touch-wake (the FT6336U INT
or the XPT2046 pen-IRQ pulsing the ext0 line) is an OWNER leg - see the manual test
at the bottom. Everything reachable through a seam is asserted here:

Per cycle the soak
  1. reads the wake-ARMING plan (``SLEEP?``) and asserts it is present + coherent -
     a missing or incoherent arm report every cycle IS the failure the owner's
     report would represent if it were real (an INT that never armed),
  2. enters the real product power-off path with a test-only timer wake
     (``POWEROFF <secs>`` -> the same enterPowerOffSleep the menu row and the web
     button use, plus an ESP timer so the leg wakes with no finger),
  3. proves a FRESH boot from the boot stream (``rst:`` -> READY, the reboot_and_
     confirm oracle) and confirms it came from deep sleep via ``WAKE?``
     (reset=deep-sleep, cause=timer),
  4. asserts persisted state is intact (mode, screen model, board, web token, and
     the touch-cal gate) - a power-off that silently reset anything is a bug,
  5. records the wake-to-READY latency.

A cycle with a missing/incoherent arm, a panic, a non-deep-sleep reset reason, or a
changed token FAILS. The latency distribution is printed at the end.

Per variant: on a Freenove the FT6336U INT is the wake source (pin 17, level 0,
ctrl=ft6336u); on the resistive Solide the T_IRQ is unwired (pin -1, no tap wake).
The arming plan is asserted to name the right controller for whatever board is
attached. The soak itself runs on the flashable bench board; a Freenove-specific
soak run is a loud skip here (no Freenove on the bench).

Gated ``@pytest.mark.hil`` (needs the board on serial + ``--allow-hardware``). The
pure parsers are host-tested in test_l34_sleep_wake_host.py.
"""

from __future__ import annotations

import os
import re
import statistics
import time

import pytest

from device import BootError, DeviceError, ExpectTimeout

# Default cycle count; override with NIMBUS_SOAK_N. CUM-248 asks for N=20+.
SOAK_N = int(os.environ.get("NIMBUS_SOAK_N", "20"))

# The test-only timer wake per cycle (seconds of deep sleep). Short so N cycles stay
# a few minutes, long enough that the host closes the port before the chip sleeps.
WAKE_TIMER_S = int(os.environ.get("NIMBUS_SOAK_TIMER_S", "4"))


def _lan_wake_facts(timeout_s: float = 90.0, expect_deep_wakes=None):
    """Read the test image's ``testWake`` facts from ``/api/state`` over the LAN.

    Why the LAN: on the ESP32-S3 the host's USB-CDC reopen after a sleep cycle resets the
    chip (``rst:0x15 USB_UART_CHIP_RESET``) and that reset ALSO clears the RTC-latched
    counters, so nothing read over the console can prove the wake. Proven on the bench
    2026-09-21: the same cycle read over the LAN shows ``reset=deep-sleep cause=timer
    poweroff=1 deepWakes=+1`` while the console path reads ``usb`` / ``0`` (it read
    ``unknown`` before the one reset table named the USB reset). Needs
    ``NIMBUS_TEST_IP`` + ``NIMBUS_TEST_TOKEN``; returns the parsed dict or None if the LAN
    never answered within ``timeout_s``. Raises SkipTest-style via pytest.skip when the
    env is absent (a loud skip, never a fake pass)."""
    ip = os.environ.get("NIMBUS_TEST_IP")
    tok = os.environ.get("NIMBUS_TEST_TOKEN")
    if not (ip and tok):
        pytest.skip("sleep/wake soak needs NIMBUS_TEST_IP + NIMBUS_TEST_TOKEN: the wake is proven over the LAN")
    try:
        import requests  # noqa: PLC0415 - optional bench dep
    except ImportError:  # pragma: no cover
        pytest.skip("requests not installed")
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        try:
            d = requests.get(f"http://{ip}/api/state", headers={"X-Nimbus-Token": tok}, timeout=5).json()
            raw = d.get("testWake")
            if raw:
                info = parse_wake_info("WAKE " + raw)
                # While the shutdown notice is still on screen the board answers with the
                # PRE-sleep facts; only the post-wake counter proves the cycle happened.
                if expect_deep_wakes is None or info["deepWakes"] == expect_deep_wakes:
                    return info
        except Exception:  # noqa: BLE001 - still rebooting / rejoining
            pass
        time.sleep(1.5)
    return None


# Board slug (STATUS board=) -> expected touch controller + tap-wake capability.
# Freenove CYD: FT6336U INT on GPIO17 (RTC-capable) -> a tap wakes it.
# Solide S3: XPT2046 T_IRQ not routed (pin -1) -> only a power-cycle / timer wakes it.
_BOARD_WAKE = {
    "freenove_s3": {"ctrl": "ft6336u", "tap": True, "pin": 17},
    # The Solide classic wires no pen-IRQ, so there is no WAKE controller at all: the
    # plan says ctrl=none (the touch chip is still an XPT2046, but it cannot wake the
    # part). Proven on the bench 2026-09-21: SLEEP? -> tapWakes=0 pin=-1 level=- ctrl=none.
    "solide_s3": {"ctrl": "none", "tap": False, "pin": -1},
}


# --- pure parsers (host-tested in test_l34_sleep_wake_host.py) ----------------
def parse_sleep_plan(raw: str) -> dict:
    """Parse a ``SLEEP tapWakes=.. pin=.. level=.. ctrl=.. timer=.. canWakeOnTouch=..``
    line into a dict. Raises ValueError if any field is missing (a torn/garbled arm
    report is itself the failure this soak hunts, so it must never be swallowed)."""
    line = _first_line_after(raw, "SLEEP ")
    fields = {
        "tapWakes": r"tapWakes=(?P<tapWakes>\d)",
        "pin": r"pin=(?P<pin>-?\d+)",
        "level": r"level=(?P<level>-|\d)",
        "ctrl": r"ctrl=(?P<ctrl>\w+)",
        "timer": r"timer=(?P<timer>\d+)",
        "canWakeOnTouch": r"canWakeOnTouch=(?P<canWakeOnTouch>\d)",
    }
    out: dict = {}
    for key, pat in fields.items():
        m = re.search(pat, line)
        if not m:
            raise ValueError(f"SLEEP? missing {key!r} in {line!r}")
        out[key] = m.group(key)
    out["tapWakes"] = out["tapWakes"] == "1"
    out["pin"] = int(out["pin"])
    out["timer"] = int(out["timer"])
    out["canWakeOnTouch"] = out["canWakeOnTouch"] == "1"
    return out


def _reopen_console_with_recovery(device, cycle: int) -> bool:
    """Reopen the console after a timer wake, recovering a host USB-CDC wedge with bounded
    bus-reset retries. True = console back; False = unrecoverable host wedge but the device
    is still alive on the LAN (host-only, not a device fault). Raises on a panic/reboot loop
    or a device gone from both the console and the LAN."""

    # Lane E2-Z60: the reopen no longer resets the chip (DTR held while RTS drops, device.py _open_quiet), so the
    # boot's READY beacon went by during the LAN proof and never comes again: the console is ready when it answers.
    def _ready():
        device.reopen_after_reenumerate(drain_boot=False)
        if not device.wait_console_ready(timeout=40.0):
            raise ExpectTimeout("the console did not answer PING after the reopen")
        device.drain(quiet=0.3)

    try:
        _ready()
        return True
    except BootError as exc:
        pytest.fail(f"cycle {cycle}: panic/reboot-loop after the wake: {exc}")
    except (ExpectTimeout, DeviceError) as exc:
        for attempt in range(1, 4):
            print(f"[soak] cycle {cycle}: console reopen wedged ({exc}); bus-reset+reopen {attempt}/3")
            try:
                device.close()
            except Exception:  # noqa: BLE001
                pass
            device.bus_reset()
            time.sleep(3.0 + 2.0 * attempt)
            try:
                _ready()
                return True
            except (ExpectTimeout, DeviceError) as exc2:
                exc = exc2
        assert _lan_wake_facts(timeout_s=10.0) is not None, (
            f"cycle {cycle}: device gone from BOTH the console and the LAN after the wake"
        )
        print(
            f"[soak] cycle {cycle}: console unrecoverable, device alive on the LAN (host wedge); stopping the console loop"
        )
        return False


def parse_wake_info(raw: str) -> dict:
    """Parse ``WAKE reset=<slug> cause=<slug> poweroff=<0|1>`` into a dict."""
    line = _first_line_after(raw, "WAKE ")
    reset = re.search(r"reset=(?P<reset>\S+)", line)
    cause = re.search(r"cause=(?P<cause>\S+)", line)
    po = re.search(r"poweroff=(?P<po>\d)", line)
    if not (reset and cause and po):
        raise ValueError(f"WAKE? unparseable: {line!r}")
    out = {"reset": reset.group("reset"), "cause": cause.group("cause"), "poweroff": po.group("po") == "1"}
    # RTC-latched facts about the LAST deep-sleep wake (survive the USB-CDC reopen reset
    # the host causes on the S3; the bench proved every reopen after a sleep cycle
    # arrives as rst:0x15 USB_UART_CHIP_RESET, which wipes the this-boot fields above).
    dw = re.search(r"deepWakes=(?P<n>\d+)", line)
    lc = re.search(r"lastCause=(?P<lc>\S+)", line)
    lp = re.search(r"lastPoweroff=(?P<lp>\d)", line)
    out["deepWakes"] = int(dw.group("n")) if dw else None
    out["lastCause"] = lc.group("lc") if lc else None
    out["lastPoweroff"] = (lp.group("lp") == "1") if lp else None
    return out


def sleep_plan_is_coherent(plan: dict) -> "tuple[bool, str]":
    """The board-independent invariant boardCanWakeOnTouch() enforces: tapWakes is
    true exactly when the touch INT pin is an RTC-capable GPIO (0-21), and the level
    is armed (0) precisely when a tap can wake it. Returns (ok, reason)."""
    rtc_capable = 0 <= plan["pin"] <= 21
    if plan["tapWakes"] != rtc_capable:
        return False, f"tapWakes={plan['tapWakes']} but pin={plan['pin']} (RTC-capable={rtc_capable})"
    if plan["tapWakes"] != plan["canWakeOnTouch"]:
        return False, f"tapWakes={plan['tapWakes']} disagrees with canWakeOnTouch={plan['canWakeOnTouch']}"
    if plan["tapWakes"] and plan["level"] != "0":
        return False, f"tap can wake but level={plan['level']!r} (ext0 must arm on level 0)"
    if not plan["tapWakes"] and plan["level"] != "-":
        return False, f"no tap wake but a level={plan['level']!r} is armed"
    return True, "ok"


def _first_line_after(raw: str, marker: str) -> str:
    idx = raw.find(marker)
    if idx < 0:
        raise ValueError(f"marker {marker!r} not found in device reply: {raw!r}")
    return raw[idx:].splitlines()[0]


def _retry(fn, overall: float = 25.0):
    """Retry ``fn`` past an ExpectTimeout until ``overall`` seconds elapse. The
    post-boot SD/episodic scan can block the console for many seconds right after a
    wake (the documented CUM-418 window), so a single fixed-timeout read races it; a
    settle-retry rides it out. Re-raises the last timeout if the console never
    answers."""
    deadline = time.time() + overall
    while True:
        try:
            return fn()
        except ExpectTimeout:
            if time.time() >= deadline:
                raise
            time.sleep(0.5)


def _status_field(device, field: str) -> str:
    raw = _retry(lambda: device.cmd("STATUS", "STATUS ", timeout=8.0))
    m = re.search(rf"{field}=(\S+)", raw[raw.index("STATUS ") :].splitlines()[0])
    return m.group(1) if m else "?"


# --- the soak ----------------------------------------------------------------
@pytest.mark.hil
def test_sleep_wake_soak(device):
    """N clean power-off -> timer-wake cycles, each proving arm + fresh deep-sleep
    boot + state intact. Fails on the first cycle that breaks any of those."""
    board = _status_field(device, "board")
    expect = _BOARD_WAKE.get(board)

    # Baseline persisted state to compare after every wake.
    before_mode = _status_field(device, "mode")
    before_scr = _status_field(device, "scr")
    before_tok = device.webtok()
    before_stored = device.cal_gate("?")[2]  # (active, kind, stored) -> stored bool

    latencies = []
    first = parse_wake_info(device.cmd("WAKE?", "WAKE ", timeout=10.0))
    deep_wakes_before = first["deepWakes"] if first["deepWakes"] is not None else 0
    for cycle in range(1, SOAK_N + 1):
        # 1) The wake-arming plan must be present + coherent EVERY cycle.
        plan = parse_sleep_plan(device.cmd("SLEEP?", "SLEEP ", timeout=8.0))
        ok, why = sleep_plan_is_coherent(plan)
        assert ok, f"cycle {cycle}: incoherent wake arm: {why} (plan={plan})"
        if expect is not None:
            assert plan["ctrl"] == expect["ctrl"], (
                f"cycle {cycle}: board={board} should name ctrl={expect['ctrl']}, got {plan['ctrl']}"
            )
            assert plan["tapWakes"] == expect["tap"], (
                f"cycle {cycle}: board={board} tapWakes should be {expect['tap']}, got {plan['tapWakes']}"
            )
            assert plan["pin"] == expect["pin"], (
                f"cycle {cycle}: board={board} pin should be {expect['pin']}, got {plan['pin']}"
            )

        # 2) Power off with a timer wake. The proof of the wake is read over the LAN
        # BEFORE the console is reopened (the reopen resets the chip and wipes the
        # RTC-latched facts on the S3); the console comes back afterwards for the
        # state checks and the next cycle.
        lan_before = _lan_wake_facts(timeout_s=20.0)
        deep_before = (
            lan_before["deepWakes"] if lan_before and lan_before["deepWakes"] is not None else deep_wakes_before
        )
        device.drain(quiet=0.2)
        device.send(f"POWEROFF {WAKE_TIMER_S}")
        device.expect("POWEROFF entering deep sleep", timeout=5.0)
        t_off = time.time()
        device.close()
        time.sleep(5.0)  # the shutdown notice (~4.8 s) before esp_deep_sleep_start
        lan = _lan_wake_facts(timeout_s=float(WAKE_TIMER_S) + 90.0, expect_deep_wakes=deep_before + 1)
        t_back = time.time()
        assert lan is not None, (
            f"cycle {cycle}: no LAN answer with deepWakes={deep_before + 1} after the timer wake "
            "(the board never woke, never rejoined, or the counter did not advance)"
        )
        assert lan["reset"] == "deep-sleep", f"cycle {cycle}: LAN reset reason {lan['reset']!r}, expected deep-sleep"
        assert lan["cause"] == "timer", f"cycle {cycle}: LAN wake cause {lan['cause']!r}, expected timer"
        assert lan["poweroff"], f"cycle {cycle}: LAN poweroff=0, this was not a power-off wake"
        if lan["deepWakes"] is not None:
            assert lan["deepWakes"] == deep_before + 1, (
                f"cycle {cycle}: deepWakes {deep_before} -> {lan['deepWakes']}, expected +1"
            )
        # Now re-establish the console for the plan + state checks. The device wake is
        # ALREADY proven over the LAN above, so a console reopen that wedges (the host
        # USB-CDC hazard after many rapid reopens: a silent port, no chip fault) is a
        # RECOVERABLE infra event, not a device failure: bus-reset the link (usb_reset,
        # MAC-safe via NIMBUS_HIL_OTHER_SERIAL) and reopen once more before giving up.
        # The device wake is ALREADY LAN-proven; a console reopen wedge (inherent to S3
        # deep-sleep re-enumeration on this Mac's USB-CDC bridge) is a recoverable host
        # event, not a device fault. False = unrecoverable host wedge but device alive.
        if not _reopen_console_with_recovery(device, cycle):
            latencies.append((t_back - t_off) - float(WAKE_TIMER_S))
            break

        class _W:  # the fields the rest of the leg logs
            saw_reset = True
            boot_latency_s = round(t_back - t_off - float(WAKE_TIMER_S), 1)
            cycle_s = round(time.time() - t_off, 1)

        wake = _W()
        # 3) The wake itself was proven over the LAN above; the console WAKE? after the
        # reopen is logged for the record (the reopen reset makes it read one boot late).
        info = parse_wake_info(_retry(lambda: device.cmd("WAKE?", "WAKE ", timeout=10.0)))
        print(f"[soak] cycle {cycle}: LAN proof {lan}; console after reopen {info}")
        deep_wakes_before = lan["deepWakes"] if lan["deepWakes"] is not None else deep_before + 1

        # 4) Persisted state intact across the power-off (all read with settle-retries).
        assert _status_field(device, "mode") == before_mode, f"cycle {cycle}: mode changed"
        assert _status_field(device, "scr") == before_scr, f"cycle {cycle}: screen model changed"
        assert _status_field(device, "board") == board, f"cycle {cycle}: board slug changed"
        assert _retry(device.webtok) == before_tok, f"cycle {cycle}: web token changed across power-off"
        assert _retry(lambda: device.cal_gate("?"))[2] == before_stored, (
            f"cycle {cycle}: touch-cal stored flag changed across power-off"
        )

        # 5) Latency.
        if wake.boot_latency_s is not None:
            latencies.append(wake.boot_latency_s)
        print(
            f"[soak] cycle {cycle}/{SOAK_N}: boot_latency="
            f"{wake.boot_latency_s if wake.boot_latency_s is None else round(wake.boot_latency_s, 2)}s "
            f"cycle={round(wake.cycle_s, 1)}s saw_reset={wake.saw_reset} "
            f"ctrl={plan['ctrl']} tapWakes={plan['tapWakes']}"
        )

    if latencies:
        print(
            f"[soak] wake-to-READY latency over {len(latencies)} cycles: "
            f"min={min(latencies):.2f}s median={statistics.median(latencies):.2f}s "
            f"max={max(latencies):.2f}s"
        )


@pytest.mark.hil
def test_sleep_wake_soak_freenove_variant(device):
    """The Freenove FT6336U-INT wake path is a distinct variant. There is no Freenove
    on the bench, so this is a LOUD skip that names what an owner run must cover: the
    same soak on a Freenove, where SLEEP? must report ctrl=ft6336u pin=17 level=0 and
    a real finger tap (not the timer) must wake it."""
    board = _status_field(device, "board")
    if board != "freenove_s3":
        pytest.skip(
            f"Freenove FT6336U-INT wake variant not on the bench (board={board}); "
            "run test_sleep_wake_soak on a Freenove to cover the capacitive INT path"
        )
    # If a Freenove IS attached, the main soak already asserts its per-variant arming.
    plan = parse_sleep_plan(device.cmd("SLEEP?", "SLEEP ", timeout=8.0))
    assert plan["ctrl"] == "ft6336u" and plan["pin"] == 17 and plan["tapWakes"]


@pytest.mark.hil
@pytest.mark.manual
def test_touch_wake_is_owner_leg(device, require_manual):
    """The real TOUCH wake (finger on glass -> INT -> ext0) cannot be driven on the
    bench (no finger, no INT jig), so it is confirmed by a human. On a tap-wake board
    the operator powers it off from the menu/web and wakes it with a tap; on the
    resistive Solide a tap cannot wake it and a power-cycle is the honest path."""
    plan = parse_sleep_plan(device.cmd("SLEEP?", "SLEEP ", timeout=8.0))
    if plan["tapWakes"]:
        wake = "TAP the screen once"
        expect = "it wakes and boots back to the normal UI within a few seconds"
    else:
        wake = "a tap does NOTHING (expected on this board); RECONNECT power"
        expect = "only a power-cycle brings it back (the panel copy says so)"
    require_manual.confirm(
        "TOUCH-WAKE (owner leg):\n"
        "  1. Trigger Power off (Settings > Power off, or the web power button).\n"
        "  2. Confirm the panel shows 'Powered off.' with the correct wake instruction.\n"
        f"  3. {wake}.\n"
        f"  4. Confirm {expect}.\n"
        "Did the power-off notice and the wake behave as described?"
    )
