"""Every tool engine 2 registers has its action rule (lane E2-SET1, v6.1.0 T1).

On engine 2 a tool with no row of lib/core/src/orch_action_rules.cpp is refused to everyone (default-deny: the
unknown row no longer lets the owner run it), so a new tool shipped without its row would be dead. The registrations
are read the way test_tool_tables_registered.py reads them (its scan), the rows from kRows, and engine 2's family map
(plainFamilyKey: schedule by its operation, the kFamily pairs) and the connected servers' "mcp." prefix count as rows.
A router (setRouter: `more`) is never asked about by the access resolver (orch_tool_registry.cpp: the tool it routes
to is). The counter-test plants an unrowed registration.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(__file__))
import test_tool_tables_registered as scan  # noqa: E402

FAMILY = re.compile(r'\{"([a-z_]+)",\s*"([a-z_.]+)"\}')


def family_names(actions: str) -> set[str]:
    """The engine-2 names plainFamilyKey maps to an engine-1 row (kFamily, and the operations of schedule)."""
    body = actions[actions.index("static std::string plainFamilyKey(") :]
    body = body[: body.index("\n}\n")]
    names = {a for a, _ in FAMILY.findall(body)}
    names |= set(re.findall(r'if \(name == "([a-z_]+)"\)', body))
    return names


def routers() -> set[str]:
    """The tools registered as routers (setRouter with a named constant or a literal), with their wire spelling."""
    names, constants = set(), {}
    for _rel, path in scan._sources(scan.REPO):
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        constants.update(scan.CONSTANT.findall(text))
        names |= set(re.findall(r'\bsetRouter\(\s*"?(\w+)"?\s*\)', text))
    return {constants.get(n, n) for n in names}


def unruled(names: set[str], keys: set[str], family: set[str]) -> list[str]:
    wire = {k.replace(".", "_") for k in keys}
    out = []
    for n in sorted(names):
        if n in keys or n in wire or n in family or n in ROUTERS or n.startswith("mcp."):
            continue
        out.append(n)
    return out


ROUTERS = routers()


def _check(planted: str = "") -> list[str]:
    e2, _both = scan.registered_names()
    actions = scan._read(scan.ACTIONS)
    if planted:
        e2 = e2 | {planted}
    return unruled(e2, scan.action_keys(actions), family_names(actions))


def test_every_engine_2_tool_has_an_action_rule():
    missing = _check()
    assert missing == [], f"engine-2 tools with no action rule (refused to everyone on engine 2): {missing}"


def test_the_scan_reads_tools_and_rows():
    e2, _ = scan.registered_names()
    actions = scan._read(scan.ACTIONS)
    assert {"device.control", "read_file", "more"} <= e2 or {"device.control", "read_file"} <= e2
    assert "device.control" in scan.action_keys(actions)
    assert {"schedule", "note", "agent_list"} <= family_names(actions)
    assert "more" in ROUTERS


def test_counter_an_unrowed_tool_fails():
    assert _check("brand_new_tool") == ["brand_new_tool"]
