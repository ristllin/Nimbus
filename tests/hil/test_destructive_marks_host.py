"""No documented selection reaches a leg that erases the card or factory-resets the board by accident (lane E2-F1,
rulings 208 H and 214 G).

The gate's device step runs ``-m hil``, its LAN step ``-m "net and not manual"``, and its factory-reset step
``-m destructive`` (tools/release_gate/run_gate.py, tests/hil/README.md, docs/testing-tiers.md). A command-line
``-m`` replaces pytest.ini's default deselect. So the selection is asked of pytest itself (``--collect-only`` in a
subprocess, in this directory, under its pytest.ini and conftest): every way of marking a leg (module, class,
function, parametrize, conftest-added) is seen, in every subdirectory.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

pytestmark = pytest.mark.host

HERE = Path(__file__).resolve().parent
CARD_MODULE = "test_card_format.py"

# The documented lines' selections (run_gate.py's battery, README.md, docs/testing-tiers.md), and the default.
DOCUMENTED = [
    None,
    "hil",
    "hil and not manual",
    "hil and not manual and not destructive",
    "net and not manual",
    "net",
    "manual",
    "destructive",
]


def selected(root: Path, expr: "str | None") -> "list[str]":
    """The node ids pytest collects under `root` for `-m expr` (None: pytest.ini's default)."""
    cmd = [sys.executable, "-m", "pytest", "--collect-only", "-q", "-p", "no:cacheprovider"]
    if expr is not None:
        cmd += ["-m", expr]
    env = {k: v for k, v in os.environ.items() if not k.startswith("PYTEST_")}
    out = subprocess.run(cmd, cwd=root, env=env, capture_output=True, text=True, timeout=120)
    assert out.returncode in (0, 5), f"collection under {root} for -m {expr!r} failed:\n{out.stdout}\n{out.stderr}"
    return [ln.strip() for ln in out.stdout.splitlines() if "::" in ln]


def card_legs(ids: "list[str]") -> "list[str]":
    return [i for i in ids if i.split("::")[0].endswith(CARD_MODULE)]


def test_the_card_legs_are_selected_only_by_their_own_marker():
    own = card_legs(selected(HERE, "card_erase"))
    assert len(own) >= 3, f"-m card_erase does not select the card legs: {own}"  # the scan really sees them
    for expr in DOCUMENTED:
        assert card_legs(selected(HERE, expr)) == [], f"-m {expr!r} selects a card-erasing leg"


def test_no_destructive_leg_is_in_the_hil_or_net_selection():
    assert selected(HERE, "(destructive or card_erase) and (hil or net)") == []


@pytest.fixture
def mini(tmp_path: Path) -> Path:
    shutil.copy(HERE / "pytest.ini", tmp_path / "pytest.ini")
    return tmp_path


@pytest.mark.parametrize(
    "src",
    [
        "import pytest\npytestmark = [pytest.mark.card_erase, pytest.mark.hil]\ndef test_a():\n    pass\n",
        "import pytest\n@pytest.mark.hil\nclass TestX:\n    @pytest.mark.card_erase\n    def test_a(self):\n        pass\n",
        "import pytest\n@pytest.mark.parametrize('x', [pytest.param(1, marks=pytest.mark.hil)])\n"
        "@pytest.mark.card_erase\ndef test_a(x):\n    pass\n",
        "import pytest\nfrom pytest import mark\npytestmark = mark.card_erase\n@mark.destructive\ndef test_a():\n    pass\n",
    ],
)
def test_the_check_catches_each_way_of_marking(mini: Path, src: str):
    sub = mini / "sub"
    sub.mkdir()
    (sub / CARD_MODULE).write_text(src, encoding="utf-8")
    caught = [e for e in DOCUMENTED if card_legs(selected(mini, e))]
    assert caught, "a card leg also marked hil or destructive was not seen by any documented selection"


def test_a_card_erase_only_leg_passes(mini: Path):
    (mini / CARD_MODULE).write_text(
        "import pytest\npytestmark = pytest.mark.card_erase\ndef test_a():\n    pass\n", encoding="utf-8"
    )
    assert card_legs(selected(mini, "card_erase"))
    assert not any(card_legs(selected(mini, e)) for e in DOCUMENTED)
