"""The board is left as each leg found it (lane E2-Z67 item 2).

Board session thirteen: one leg left the device clock in January 2027, one moved the head to Anthropic and removed
the OpenAI key, the mock-head legs left 453 cents on the spend counter. board_state.py reads the state before a leg,
compares after it, and plans the calls that put it back; the conftest's autouse fixture runs the plan and names the
leg in the run's report.
"""

from __future__ import annotations

import pytest

import board_state as bs

pytestmark = pytest.mark.host

ORCH = {
    "orchHost": "openai",
    "provPrio": "openai,anthropic,mistral",
    "sfxVol": 0,
    "ttsOn": False,
    "hasTg": False,
    "providers": {
        "openai": {"keyField": "oaiKey", "hasKey": True, "orchModel": "gpt-6-luna"},
        "anthropic": {"keyField": "antKey", "hasKey": False, "orchModel": "claude-sonnet-5-5"},
    },
}


def snap(orch=ORCH, epoch=1796610000, skew=0, spent=12, limit=2000, fault="0x00"):
    return bs.snapshot(
        orch,
        f"CLOCK skew={skew} epoch={epoch} local=2026-12-07 02:00 valid=1",
        '{"limitCents":%d,"spentCents":%d,"frozen":false}' % (limit, spent),
        f"FAULT mask={fault}",
        host_now=1796610000,
    )


def test_an_unchanged_board_needs_nothing():
    assert bs.plan(snap(), snap()) == []


def test_the_head_the_keys_the_clock_and_the_counter_are_put_back():
    after_orch = {
        **ORCH,
        "orchHost": "anthropic",
        "providers": {
            "openai": {"keyField": "oaiKey", "hasKey": False, "orchModel": "gpt-6-luna"},
            "anthropic": {"keyField": "antKey", "hasKey": True, "orchModel": "claude-sonnet-5-5"},
        },
    }
    steps = bs.plan(snap(), snap(orch=after_orch, epoch=1798848141, spent=453, limit=100000, fault="0x01"))
    kinds = [s[0] for s in steps]
    assert ("web", {"oaiKey": bs.RESTORE_KEY}) in [(s[0], s[1]) for s in steps]  # the key that was there
    assert ("web", {"clr_antKey": "1"}) in [(s[0], s[1]) for s in steps]  # the key that was not
    assert ("web", {"orchHost": "openai", "orchM_openai": "gpt-6-luna"}) in [(s[0], s[1]) for s in steps]
    assert ("console", "CLOCK 1796610000") in [(s[0], s[1]) for s in steps]
    assert ("console", "SPENDSET limit 2000") in [(s[0], s[1]) for s in steps]
    assert ("console", "SPENDSET 12") in [(s[0], s[1]) for s in steps]
    assert ("console", "FAULT clear") in [(s[0], s[1]) for s in steps]
    assert kinds.count("web") >= 3


def test_a_clock_within_two_minutes_is_left_alone():
    assert bs.plan(snap(), snap(epoch=1796610000 + 90)) == []


def test_an_allowlist_left_behind_is_put_back_even_with_the_token_cleared():
    """Lane E2-Z67d: a leg cleared its bot token but left the test chat on the allowlist; has_tg read false before
    and after, so nothing was put back and the board kept a chat on its allowlist."""
    before = snap(dict(ORCH, tgAllow=""))
    after = snap(dict(ORCH, tgAllow="900000001"))
    assert bs.plan(before, after) == [("web", {"tgAllow": ""})]
    with_token = snap(dict(ORCH, hasTg=True, tgAllow="900000001"))
    assert bs.plan(before, with_token) == [("web", {"clr_tgToken": "1", "tgAllow": ""})]
    assert bs.plan(before, snap(dict(ORCH, tgAllow=""))) == []
