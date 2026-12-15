"""Every tool a table names is a tool some engine registers (lane E2-PAR1, parity audit
tools-docs-name-missing-tools, 15 Dec 2026).

The group table (orch_tool_groups.cpp), the unattended policy (orch_unattended_policy.cpp), the
transcript rules (orch_tx_rules.cpp, orch_tx_digest.cpp, plain_truth.cpp, plain_compact.cpp) and the
tool tables of the docs the model reads (docs/plain/e2-tool-catalog.md, docs/plain/engine2.md) named
move_file and read_pdf, which no engine registers, so the assistant was told it could move files and
read PDFs. This test fails any such name, whichever it is: a table row is a tool registered in src/,
lib/ or nimbusd/src (an engine-1 or engine-2 registry), or, in the unattended policy only, a key of the
action rules (an argument-narrowed key such as send.other_chat or device.led). A registry name's wire
spelling counts as the name (the providers' wire writes device.status as device_status)."""

import os
import re

REPO = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
SOURCE_DIRS = ("src", "lib", os.path.join("nimbusd", "src"))
NAME = r"[a-z][a-z0-9_.]*"
REGISTERS = (
    re.compile(r'\badd\(\s*"(' + NAME + r')"'),  # reg.add, g_reg.add, reg_.add, a binding's add helper
    re.compile(r'\bbind(?:Declared)?\(\s*\w+\s*,\s*"(' + NAME + r')"'),
    re.compile(r'\btoolDecl\(\s*"(' + NAME + r')"\s*\)'),
)
ADD_CONSTANT = re.compile(r"\badd\(\s*(?:[\w:]+::)?(k\w+)\s*,")
CONSTANT = re.compile(r'\bconstexpr\s+(?:const\s+)?char\s+(k\w+)\[\]\s*=\s*"(' + NAME + r')"')


def _read(rel):
    with open(os.path.join(REPO, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


def registered_names(repo=REPO):
    names, used, constants = set(), set(), {}
    for top in SOURCE_DIRS:
        for d, _, files in os.walk(os.path.join(repo, top)):
            for fn in files:
                if not fn.endswith((".cpp", ".h")):
                    continue
                with open(os.path.join(d, fn), encoding="utf-8", errors="replace") as f:
                    text = f.read()
                for pat in REGISTERS:
                    names.update(pat.findall(text))
                used.update(ADD_CONSTANT.findall(text))
                constants.update(CONSTANT.findall(text))
    names.update(constants[k] for k in used if k in constants)
    names.update(n.replace(".", "_") for n in list(names))  # the wire spelling (device.status: device_status)
    return names


def _rows(rel, pattern):
    return re.findall(pattern, _read(rel), re.M)


def group_table():
    return _rows("lib/core/src/orch_tool_groups.cpp", r'^\s*\{"(' + NAME + r')",\s*"[a-z_]*",\s*EC::')


def unattended_policy():
    return _rows("lib/core/src/orch_unattended_policy.cpp", r'^\s*\{"(' + NAME + r')",\s*U::')


def action_rule_keys():
    return set(_rows("lib/core/src/orch_action_rules.cpp", r'^\s*\{"(' + NAME + r')",\s*R::'))


def _body(rel, start):
    text = _read(rel)
    at = text.index(start)
    return text[at : text.index("}", text.index("{", at))]


def transcript_rules():
    names = []
    for rel, start in (
        ("lib/core/src/orch_tx_rules.cpp", "bool isPathWrite("),
        ("lib/core/src/orch_tx_rules.cpp", "bool isPathRead("),
        ("lib/core/src/orch_tx_digest.cpp", "bool changesFileSet("),
    ):
        names += re.findall(r'== "(' + NAME + r')"', _body(rel, start))
    names += _rows("lib/harness/src/plain_truth.cpp", r'\{"(' + NAME + r')",\s*Kind::')
    text = _read("lib/harness/src/plain_compact.cpp")
    at = text.index("kChange[] = {")
    names += re.findall(r'"(' + NAME + r')"', text[at : text.index("};", at)])
    return names


DOCS = ("docs/plain/e2-tool-catalog.md", "docs/plain/engine2.md")


def docs_tables():
    """The tool names in the docs' tool tables: a row of the always-on table starts with a
    backticked tool; a row of the behind-more table starts with a group the group table holds."""
    groups = set(re.findall(r'\{"([a-z_]+)", "[^"]*"\}', _read("lib/core/src/orch_tool_groups.cpp")))
    names = []
    for rel in DOCS:
        for line in _read(rel).splitlines():
            m = re.match(r"\|\s*`(" + NAME + r")`\s*\|", line)
            if m:
                names.append(m.group(1))
                continue
            m = re.match(r"\|\s*([a-z_]+)\s*\|(.*)\|\s*$", line)
            if m and m.group(1) in groups:
                names += re.findall(r"`(" + NAME + r")`\s*(?:\(|,|$)", m.group(2).strip())
    return names


def unregistered(names, known):
    return sorted({n for n in names if n not in known})


def test_the_scan_sees_both_engines_registries():
    known = registered_names()
    for name in (
        "read_file",
        "write_file",
        "delete_file",
        "send",
        "schedule",
        "more",
        "web_search",
        "files.read",
        "device.status",
        "skill_list",
        "agent_start",
        "speak",
        "pdf_write",
    ):
        assert name in known, name


def test_the_scan_fails_a_planted_unregistered_row():
    known = registered_names()
    assert unregistered(["read_file", "teleport_file"], known) == ["teleport_file"]


def test_every_tool_in_the_group_table_is_registered():
    assert unregistered(group_table(), registered_names()) == []


def test_every_tool_in_the_unattended_policy_is_registered_or_an_action_key():
    assert unregistered(unattended_policy(), registered_names() | action_rule_keys()) == []


def test_every_tool_in_the_transcript_rules_is_registered():
    assert unregistered(transcript_rules(), registered_names()) == []


def test_every_tool_in_the_docs_tool_tables_is_registered():
    names = docs_tables()
    assert "pdf_write" in names and "docs.read" in names  # the tables are read
    assert unregistered(names, registered_names()) == []
