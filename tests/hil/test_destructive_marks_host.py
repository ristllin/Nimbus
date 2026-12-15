"""No documented selection reaches a leg that erases the SD card by accident (lane E2-F1, rulings 208 H, 214 G and
216 item 4).

The card legs are found by their MARKER (``-m card_erase``) across every module under tests/hil, not by file name.
Every ``-m`` expression the docs give (tools/release_gate/run_gate.py, tests/hil/README.md, AGENTS.md,
docs/testing-tiers.md: read from those files, so a new documented line is checked as soon as it is written) must
select none of them, and no leg carries card_erase together with destructive, hil or net. A command-line ``-m``
replaces pytest.ini's default deselect, so the selection is asked of pytest itself (``--collect-only`` in a
subprocess, in this directory, under its pytest.ini and conftest): every way of marking a leg (module, class,
function, parametrize, conftest-added) is seen, in every subdirectory.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

pytestmark = pytest.mark.host

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
DOCS = ("tools/release_gate/run_gate.py", "tests/hil/README.md", "AGENTS.md", "docs/testing-tiers.md")
MARK_EXPR = re.compile(r"""pytest\b[^\n]*?\s-m\s+("[^"]+"|'[^']+'|[A-Za-z0-9_]+)""")
# The lines known today; the parse must find at least these (it reads the files, it does not invent them).
KNOWN = {
    "hil",
    "net",
    "manual",
    "destructive",
    "hil or net",
    "hil and not manual",
    "net and not manual",
    "hil and not manual and not destructive",
    "hil and agent",
}
# Lane R522 (the released line): its documents give no bare "-m agent" line (engine 2's run_gate does), so "agent" is
# not in the set above, and its card legs are two (the engine-2 closed-gate leg needs the card latch this line lacks).
OWN = "card_erase"


def documented() -> "list[str]":
    """Every -m expression on a pytest line of the documents, the card legs' own line left out."""
    found = set()
    for rel in DOCS:
        for m in MARK_EXPR.finditer((ROOT / rel).read_text(encoding="utf-8")):
            found.add(m.group(1).strip("\"'"))
    found.discard(OWN)
    return sorted(found)


def selected(root: Path, expr: "str | None") -> "list[str]":
    """The node ids pytest collects under `root` for `-m expr` (None: pytest.ini's default)."""
    cmd = [sys.executable, "-m", "pytest", "--collect-only", "-q", "-p", "no:cacheprovider"]
    if expr is not None:
        cmd += ["-m", expr]
    env = {k: v for k, v in os.environ.items() if not k.startswith("PYTEST_")}
    out = subprocess.run(cmd, cwd=root, env=env, capture_output=True, text=True, timeout=120)
    assert out.returncode in (0, 5), f"collection under {root} for -m {expr!r} failed:\n{out.stdout}\n{out.stderr}"
    return [ln.strip() for ln in out.stdout.splitlines() if "::" in ln]


def reaching(root: Path, exprs) -> "dict[str, list[str]]":
    """For each expression, the card legs (by marker) it selects."""
    card = set(selected(root, OWN))
    hits = {}
    for expr in [None, *exprs]:
        got = sorted(card & set(selected(root, expr)))
        if got:
            hits[str(expr)] = got
    return hits


def test_the_documented_lines_are_read():
    assert KNOWN <= set(documented()), f"the documents' -m lines were not all found: {documented()}"


def test_no_documented_selection_reaches_a_card_leg():
    card = selected(HERE, OWN)
    assert len(card) >= 2, f"-m card_erase does not select the card legs: {card}"  # the check really sees them
    assert reaching(HERE, documented()) == {}


def test_card_erase_is_never_paired_with_a_battery_marker():
    assert selected(HERE, "card_erase and (destructive or hil or net)") == []
    assert selected(HERE, "destructive and (hil or net)") == []


@pytest.fixture
def mini(tmp_path: Path) -> Path:
    shutil.copy(HERE / "pytest.ini", tmp_path / "pytest.ini")
    (tmp_path / "sub").mkdir()
    return tmp_path


@pytest.mark.parametrize(
    "src",
    [
        "import pytest\npytestmark = [pytest.mark.card_erase, pytest.mark.hil]\ndef test_a():\n    pass\n",
        "import pytest\npytestmark = [pytest.mark.card_erase, pytest.mark.destructive]\ndef test_a():\n    pass\n",
        "import pytest\n@pytest.mark.net\nclass TestX:\n    @pytest.mark.card_erase\n    def test_a(self):\n        pass\n",
        "import pytest\n@pytest.mark.parametrize('x', [pytest.param(1, marks=pytest.mark.hil)])\n"
        "@pytest.mark.card_erase\ndef test_a(x):\n    pass\n",
        "import pytest\nfrom pytest import mark\npytestmark = mark.card_erase\n@mark.manual\ndef test_a():\n    pass\n",
    ],
)
def test_the_check_catches_each_way_of_marking_in_any_module(mini: Path, src: str):
    (mini / "sub" / "test_anything_else.py").write_text(src, encoding="utf-8")
    assert reaching(mini, documented()), "a card leg also marked for a documented line was not caught"


def test_a_card_erase_only_leg_passes(mini: Path):
    (mini / "sub" / "test_anything_else.py").write_text(
        "import pytest\npytestmark = pytest.mark.card_erase\ndef test_a():\n    pass\n", encoding="utf-8"
    )
    assert selected(mini, OWN)
    assert reaching(mini, documented()) == {}
