"""Every tool a table names is a tool an engine registers (lane E2-PAR1, parity audit
tools-docs-name-missing-tools, 15 Dec 2026; tightened after the review's par-rules-3).

The group table (orch_tool_groups.cpp), the unattended policy (orch_unattended_policy.cpp), the
transcript rules (orch_tx_rules.cpp, orch_tx_digest.cpp, plain_truth.cpp, plain_compact.cpp), the
engine-2 declarations (plain/texts.h kTools and kBehindMore) and the tool tables of the engine-2 docs
the model reads (tools/gen_docs_pack.py CURATED_E2, docs/plain/) named move_file and read_pdf, which
no engine registers, so the assistant was told it could move files and read PDFs. This test fails
any such name, whichever it is.

A registration is a registry call, read from the source: add() on a receiver named like a registry
(an identifier containing "reg", as tools/engine/list_tool_registrations.py reads them) with a
literal or a named constant as the tool's name; a binding helper's call (bindDeclared, the hosted
daemon's bind); a binding's own `add` helper (a lambda named add) called with a literal; and a
declaration looked up with toolDecl("x") in a file that registers the declaration's own name
(`add(d->name, ...)`). Any other add("x" (an OAuth field, a web-page row) is not a registration.

Engine 2's tables (the group table's engine-2 rows, the receipt kinds, the transcript rules, the
declarations, the engine-2 docs) are held to what engine 2 registers: the sites in engine 2's own
sources (tools/engine/engine2_only.txt, the device bindings list_tool_registrations.py names, the
plain/ headers, the hosted daemon's engine-2 files) and the two shared registrars an engine-2 binding
calls (calc, more), outside the engine-1 guard. The shared unattended policy and the
group table's engine-1 rows are held to either engine's registrations; in the policy an action-rule
key also counts (an argument-narrowed key such as send.other_chat or device.led). A registry name's
wire spelling counts as the name (the providers' wire writes device.status as device_status)."""

import os
import re
import sys

HERE = os.path.dirname(__file__)
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(REPO, "tools", "engine"))
sys.path.insert(0, os.path.join(REPO, "tools"))
import gen_docs_pack  # noqa: E402
import list_engine1_includes as lister  # noqa: E402
import list_tool_registrations as regs  # noqa: E402

SOURCE_DIRS = ("src", "lib", os.path.join("nimbusd", "src"))
NAME = r"[a-z][a-z0-9_.]*"
RECEIVER_ADD = re.compile(r'\b\w*[Rr]eg\w*\s*(?:\.|->)\s*add\(\s*(?:"(' + NAME + r')"|(?:[\w:]+::)?(k\w+)\s*,)')
HELPER = re.compile(r'\b(?:bindDeclared|bind)\(\s*\w+\s*,\s*(?:"(' + NAME + r')"|(k\w+)\s*,)')
PAIR = re.compile(r'\bmake_pair\(\s*"(' + NAME + r')"')
LOCAL_ADD_DEF = re.compile(r"\bauto\s+add\s*=\s*\[")
LOCAL_ADD = re.compile(r'(?<![.>\w])add\(\s*"(' + NAME + r')"\s*,')
DECL_ADD = re.compile(r"\badd\(\s*\w+->name\b")
DECL_LOOKUP = re.compile(r'\btoolDecl\(\s*"(' + NAME + r')"\s*\)')
CONSTANT = re.compile(r'\bconstexpr\s+(?:const\s+)?char\s+(k\w+)\[\]\s*=\s*"(' + NAME + r')"')


def _read(rel):
    with open(os.path.join(REPO, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


def _wire(names):
    return names | {n.replace(".", "_") for n in names}


def _line_of(text, pos):
    return text.count("\n", 0, pos) + 1


def registrations(text):
    """(name, line) for every registration site in one source text; a named constant comes back
    as ('=kName', line) for the caller to resolve."""
    out = [(m.group(1) or "=" + m.group(2), _line_of(text, m.start())) for m in RECEIVER_ADD.finditer(text)]
    out += [(m.group(1) or "=" + m.group(2), _line_of(text, m.start())) for m in HELPER.finditer(text)]
    if "bindDeclared(reg, t.first" in text:  # a table of (name, handler) pairs bound in a loop
        out += [(m.group(1), _line_of(text, m.start())) for m in PAIR.finditer(text)]
    # A binding's own `add` lambda counts only when it registers a declared tool (toolDecl inside it).
    if any("toolDecl" in text[m.start() : m.start() + 300] for m in LOCAL_ADD_DEF.finditer(text)):
        out += [(m.group(1), _line_of(text, m.start())) for m in LOCAL_ADD.finditer(text)]
    if DECL_ADD.search(text):
        out += [(m.group(1), _line_of(text, m.start())) for m in DECL_LOOKUP.finditer(text)]
    return out


def _sources(repo):
    for top in SOURCE_DIRS:
        for d, _, files in os.walk(os.path.join(repo, top)):
            for fn in files:
                if fn.endswith((".cpp", ".h")):
                    path = os.path.join(d, fn)
                    yield os.path.relpath(path, repo).replace(os.sep, "/"), path


E2_SHARED = ("lib/core/src/orch_calc_tool.cpp", "lib/core/src/orch_tool_groups.cpp")
E2_GLOBS = (
    r"lib/harness/include/nimbus/harness/plain/",
    r"nimbusd/src/(engine2_|hosted_e2_|hosted_code|hosted_pdf|plain_rig)",
)


def engine2_files(repo=REPO):
    with open(os.path.join(repo, "tools", "engine", "engine2_only.txt"), encoding="utf-8") as fh:
        listed = {ln.split("#", 1)[0].strip() for ln in fh if ln.split("#", 1)[0].strip()}
    return listed | set(regs.ENGINE2_REGISTRATION_FILES) | set(E2_SHARED)


def registered_names(repo=REPO):
    """(engine-2 names, every engine's names), each with its wire spelling."""
    engine1_only = lister.read_engine1_only(repo)
    e2_files = engine2_files(repo)
    sites, constants = [], {}
    for rel, path in _sources(repo):
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        constants.update(CONSTANT.findall(text))
        guarded = regs.guarded_flags(lister.strip_comments(text))
        own = rel in e2_files or any(re.match(g, rel) for g in E2_GLOBS)
        for name, line in registrations(text):
            e1 = rel in engine1_only or (line < len(guarded) and guarded[line]) or not own
            sites.append((name, e1))
    both, e2 = set(), set()
    for name, e1 in sites:
        name = constants.get(name[1:], "") if name.startswith("=") else name
        if name:
            both.add(name)
            if not e1:
                e2.add(name)
    return _wire(e2), _wire(both)


# ---- the tables, each read from a text so a counter-test can plant a row -----------------------
GROUPS = "lib/core/src/orch_tool_groups.cpp"
POLICY = "lib/core/src/orch_unattended_policy.cpp"
ACTIONS = "lib/core/src/orch_action_rules.cpp"
TX_RULES = "lib/core/src/orch_tx_rules.cpp"
TX_DIGEST = "lib/core/src/orch_tx_digest.cpp"
TRUTH = "lib/harness/src/plain_truth.cpp"
COMPACT = "lib/harness/src/plain_compact.cpp"
TEXTS = "lib/harness/include/nimbus/harness/plain/texts.h"
OLD_ROWS = "// ---- the old engine's registered tools"
# The engine-2 docs whose tables list tools (the other engine-2 docs hold commands and settings).
DOC_TOOL_TABLES = ("docs/plain/e2-tool-catalog.md", "docs/plain/engine2.md")


def group_rows(text):
    """(engine-2 rows, engine-1 rows) of the group table."""
    at = text.index(OLD_ROWS)
    row = r'^\s*\{"(' + NAME + r')",\s*"[a-z_]*",\s*EC::'
    return re.findall(row, text[:at], re.M), re.findall(row, text[at:], re.M)


def policy_rows(text):
    return re.findall(r'^\s*\{"(' + NAME + r')",\s*U::', text, re.M)


def action_keys(text):
    return set(re.findall(r'^\s*\{"(' + NAME + r')",\s*R::', text, re.M))


def _body(text, start):
    at = text.index(start)
    return text[at : text.index("}", text.index("{", at))]


def transcript_rows(rules, digest, truth, compact):
    names = []
    for text, start in ((rules, "bool isPathWrite("), (rules, "bool isPathRead("), (digest, "bool changesFileSet(")):
        names += re.findall(r'== "(' + NAME + r')"', _body(text, start))
    names += re.findall(r'\{"(' + NAME + r')",\s*Kind::', truth)
    at = compact.index("kChange[] = {")
    names += re.findall(r'"(' + NAME + r')"', compact[at : compact.index("};", at)])
    return names


def decl_rows(texts):
    names = []
    for table in ("inline constexpr ToolDecl kTools[] = {", "inline constexpr ToolDecl kBehindMore[] = {"):
        at = texts.index(table)
        names += re.findall(r'^\s*\{"(' + NAME + r')",', texts[at : texts.index("\n};", at)], re.M)
    return names


def docs_rows(text, groups):
    """The tool names in a doc's tool tables: a row that starts with a backticked tool, and a
    behind-more row (a group the group table holds, then its backticked tools)."""
    names = []
    for line in text.splitlines():
        m = re.match(r"\|\s*`(" + NAME + r")`\s*\|", line)
        if m:
            names.append(m.group(1))
            continue
        m = re.match(r"\|\s*([a-z_]+)\s*\|(.*)\|\s*$", line)
        if m and m.group(1) in groups:
            names += re.findall(r"`(" + NAME + r")`\s*(?:\(|,|$)", m.group(2).strip())
    return names


def group_names(text):
    return set(re.findall(r'\{"([a-z_]+)", "[^"]*"\}', text))


def unregistered(names, known):
    return sorted({n for n in names if n not in known})


def tables(e2, both, planted=None):
    """Each table's unregistered names, with `planted` rows added to each."""
    extra = list(planted or [])
    groups_text = _read(GROUPS)
    e2_rows, e1_rows = group_rows(groups_text)
    groups = group_names(groups_text)
    rows = transcript_rows(_read(TX_RULES), _read(TX_DIGEST), _read(TRUTH), _read(COMPACT))
    out = {
        "group table (engine 2)": unregistered(e2_rows + extra, e2),
        "group table (engine 1)": unregistered(e1_rows + extra, both),
        "unattended policy": unregistered(policy_rows(_read(POLICY)) + extra, both | action_keys(_read(ACTIONS))),
        "transcript rules": unregistered(rows + extra, e2),
        "declarations": unregistered(decl_rows(_read(TEXTS)) + extra, e2),
    }
    for doc in DOC_TOOL_TABLES:
        out[doc] = unregistered(docs_rows(_read(doc), groups) + extra, e2)
    return out


# ---- the tests ---------------------------------------------------------------------------------
def test_the_scan_reads_registrations_not_any_add():
    e2, both = registered_names()
    for name in (
        "read_file",
        "write_file",
        "delete_file",
        "send",
        "schedule",
        "more",
        "web_search",
        "device.status",
        "device_status",
        "skill_list",
        "agent_start",
        "speak",
        "pdf_write",
        "search",
        "view",
        "memory.edit",
        "openq.edit",
        "connector_call",
        "calc",
        "note",
    ):
        assert name in e2, name
    for name in ("files.read", "memory.search", "loop.create"):
        assert name in both and name not in e2, name  # engine 1's only
    for noise in ("state", "scope", "resource", "client_id", "redirect_uri", "reply", "anthropic", "tavily"):
        assert noise not in both, noise


def test_every_table_names_only_registered_tools():
    e2, both = registered_names()
    bad = {k: v for k, v in tables(e2, both).items() if v}
    assert bad == {}


def test_the_tables_are_read():
    groups_text = _read(GROUPS)
    e2_rows, e1_rows = group_rows(groups_text)
    assert "read_file" in e2_rows and "files.read" in e1_rows
    assert "write_file" in transcript_rows(_read(TX_RULES), _read(TX_DIGEST), _read(TRUTH), _read(COMPACT))
    assert {"more", "delete_file"} <= set(decl_rows(_read(TEXTS)))
    assert "pdf_write" in docs_rows(_read("docs/plain/e2-tool-catalog.md"), group_names(groups_text))
    assert set(DOC_TOOL_TABLES) <= set(gen_docs_pack.CURATED_E2)
    # The other engine-2 docs hold no tool table this reader would miss: no behind-more row.
    for doc in gen_docs_pack.CURATED_E2:
        if doc.startswith("docs/plain/") and doc not in DOC_TOOL_TABLES:
            assert not docs_rows(_read(doc), group_names(groups_text) - {"memory", "docs", "models"}), doc


def test_counter_a_made_up_name_fails_every_table():
    e2, both = registered_names()
    for planted in ("state", "teleport_file"):
        for table, names in tables(e2, both, [planted]).items():
            assert planted in names, (table, planted)


def test_counter_an_engine_1_name_fails_every_engine_2_table():
    e2, both = registered_names()
    for table, names in tables(e2, both, ["files.read"]).items():
        shared = table in ("group table (engine 1)", "unattended policy")
        assert ("files.read" in names) != shared, table
