"""No leg anywhere in tests/hil is marked destructive together with hil or net (lane E2-F1, ruling 208 H).

The gate's device step runs ``-m hil`` and its LAN step ``-m "net and not manual"`` (tools/release_gate/run_gate.py,
tests/hil/README.md, AGENTS.md section 3). A command-line ``-m`` replaces pytest.ini's default deselect, so a leg that
erases the card or factory-resets the board and also carries ``hil`` or ``net`` would run in those selections. Every
module is read as source (no import), its module, class and function marks combined per test.
"""

from __future__ import annotations

import ast
from pathlib import Path

import pytest

pytestmark = pytest.mark.host

HERE = Path(__file__).resolve().parent


def _mark_name(node: ast.AST) -> "str | None":
    """'x' for pytest.mark.x or pytest.mark.x(...); None otherwise."""
    if isinstance(node, ast.Call):
        node = node.func
    if isinstance(node, ast.Attribute) and isinstance(node.value, ast.Attribute):
        if node.value.attr == "mark" and isinstance(node.value.value, ast.Name) and node.value.value.id == "pytest":
            return node.attr
    return None


def _marks_of(value: ast.AST) -> set:
    items = value.elts if isinstance(value, (ast.List, ast.Tuple)) else [value]
    return {n for n in (_mark_name(i) for i in items) if n}


def _module_marks(tree: ast.Module) -> set:
    marks = set()
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "pytestmark" for t in node.targets):
            marks |= _marks_of(node.value)
    return marks


def _is_test(node: ast.AST) -> bool:
    return isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.name.startswith("test")


def _decorator_marks(node: ast.AST) -> set:
    return {m for m in (_mark_name(d) for d in node.decorator_list) if m}


def _class_marks(cls: ast.ClassDef) -> set:
    marks = _decorator_marks(cls)
    for item in cls.body:
        if isinstance(item, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "pytestmark" for t in item.targets):
            marks |= _marks_of(item.value)
    return marks


def _legs(tree: ast.Module):
    """(name, marks) for every test function, with its class's marks."""
    for node in tree.body:
        if _is_test(node):
            yield node.name, _decorator_marks(node)
        elif isinstance(node, ast.ClassDef) and node.name.startswith("Test"):
            cls = _class_marks(node)
            for item in filter(_is_test, node.body):
                yield f"{node.name}.{item.name}", cls | _decorator_marks(item)


def destructive_with_selection(source: str) -> list:
    """The legs of one module that carry destructive together with hil or net."""
    tree = ast.parse(source)
    module = _module_marks(tree)
    bad = []
    for name, marks in _legs(tree):
        marks = marks | module
        if "destructive" in marks and marks & {"hil", "net"}:
            bad.append(f"{name}: {sorted(marks)}")
    return bad


def test_no_leg_is_destructive_and_in_the_hil_or_net_selection():
    files = sorted(HERE.glob("test_*.py"))
    assert len(files) > 50, "the scan did not see the suite"
    bad = {}
    destructive_modules = []
    for f in files:
        src = f.read_text(encoding="utf-8")
        found = destructive_with_selection(src)
        if found:
            bad[f.name] = found
        if "destructive" in src and "pytest.mark.destructive" in src:
            destructive_modules.append(f.name)
    assert not bad, f"destructive legs reachable by -m hil or -m net: {bad}"
    assert "test_card_format.py" in destructive_modules  # the scan really reads the marks


@pytest.mark.parametrize(
    "src",
    [
        "import pytest\npytestmark = [pytest.mark.destructive, pytest.mark.net]\ndef test_a():\n    pass\n",
        "import pytest\npytestmark = pytest.mark.destructive\n@pytest.mark.hil\ndef test_a():\n    pass\n",
        "import pytest\n@pytest.mark.destructive\n@pytest.mark.net\ndef test_a():\n    pass\n",
        "import pytest\n@pytest.mark.net\nclass TestX:\n    @pytest.mark.destructive\n    def test_a(self):\n        pass\n",
    ],
)
def test_the_scan_catches_each_way_of_marking(src):
    assert destructive_with_selection(src)


def test_a_destructive_only_leg_passes():
    src = "import pytest\npytestmark = pytest.mark.destructive\ndef test_a():\n    pass\n"
    assert destructive_with_selection(src) == []
