#!/usr/bin/env python3
"""Release gate: the state of the owner's accounts is marked where its words are made (lane E2-SML2, ruling 429).

A key, a credit, a limit or a service's own refusal is the owner's to know. In a chat that is not his (a member, a group,
a second admin) such a text is replaced once, where it enters the chat: a tool's answer in ChatBinding::dispatchCall, a
helper's reason in JobEngine::accountWhy, a photo's note in vision::notReadWords, a line in plain::accountWords. Each of
them needs the mark (ToolResult::failAccount, okAccount) or the call where the words are made. A new place that builds a
text from these words and forgets it would tell a guest that the owner is out of credit, and no other test would see it.

The scan is inverted. Two rules, over the code engine 2 compiles in src/ and lib/:
  1. A use of one of the WORD MAKERS (the park's words, the spend stop, an embedding refusal, a photo's reason) must be in
     a call that marks or replaces them, in a log line, or in KNOWN below with the reason why it reaches no other chat.
  2. A tool result built from more than fixed words (`ToolResult::fail(err)`, `fail("..." + why)`) is counted per file
     against LOCAL_FAILS, each file with where its words come from. One more, or a new file, fails until someone has
     looked: failAccount when a service's answer or an account's state can be in it, else the count and the reason here.
A line may also carry its reason itself:  // account-words: <reason>

Usage:
    python3 tools/release_gate/check_account_words.py
Exit 0 = clean; exit 1 = an unmarked place.
"""

from __future__ import annotations

import os
import re
import sys
from typing import Dict, Iterator, List, NamedTuple, Tuple

from check_critical_sections import blank_comments_and_strings
from check_notice_route import REPO, engine1_files, engine1_lines, walk

ROOTS = ("src", "lib")
MAKERS = re.compile(
    r"\bgate::words\s*\(|\bparkWords\s*\(|\bclosedWords\s*\(|\bparkedWords\s*\(|\bkSpendFrozenError\b|"
    r"\bembedFailWords\s*\(|\bembedFailReasonFor\s*\(|\bembedFailLabelReason\s*\(|\bnotReadWords\s*\(|"
    r"\brefusalNotice\s*\(|\benv_ref\s*\(\s*\)\s*\.\s*error\b"
)
MARKED = re.compile(
    r"\bfailAccount\s*\(|\bokAccount\s*\(|\baccountWhy\s*\(|\baccountWords\s*\(|\baccountHidden\s*\(|"
    r"\bdeliverAccount\s*\(|\bhlog::logf?\s*\(|\balogf?\s*\("
)
MARKER = re.compile(r"//\s*account-words:\s*(\S.*)?$")

# Where a word maker is used with no mark, and why no other chat reads it. Key: the file and a part of the line.
KNOWN: Dict[Tuple[str, str], str] = {
    (
        "lib/core/src/orch_spend_ceiling.cpp",
        "err.find(kSpendFrozenError)",
    ): "it recognises the scheduler's own error text",
    (
        "lib/core/src/orch_health_rows.cpp",
        "d += parkWords(e[i].provider, v);",
    ): "the Providers row: system.health leaves it out (okAccount), the page is the owner's",
    (
        "lib/core/src/orch_health_rows.cpp",
        'o["why"] = parkWords(e[i].provider, v);',
    ): "parksJson: /api and the console, the owner's",
    (
        "lib/core/src/orch_provider_park.cpp",
        "pick.closedWhy = parkWords(p.c_str(), v);",
    ): "an embedding pick's reason: embedFailWords carries it, marked in lexicalSearchFallback",
    ("lib/core/src/orch_memory_tools.cpp", "std::string w = embedFailWords(k, detail);"): "embedFailReasonFor itself",
    (
        "lib/core/src/orch_memory_tools.cpp",
        "std::string w = embedFailWords(classifyEmbedFail(raw, detail), detail);",
    ): "embedFailLabelReason itself",
    ("lib/core/src/orch_memory_tools.cpp", "return embedFailReasonFor(k, detail);"): "embedFailReason itself",
    (
        "lib/core/src/orch_memory_tools.cpp",
        "const std::string cause = embedFailReasonFor(t.kind, t.detail);",
    ): "memory.write: engine 2 registers memory.edit only, the owner's (setAdminOnly)",
    (
        "lib/core/src/orch_memory_tools.cpp",
        "ToolResult::fail(embedFailReasonFor(t.kind, t.detail)",
    ): "memory.write and memory.update: engine 2 has them behind memory.edit, the owner's",
    (
        "lib/core/src/orch_memory_tools.cpp",
        "std::string w = embedFailWords(t.kind, t.detail);",
    ): "doSearch: its label goes out through okAccount (lexicalSearchFallback)",
    (
        "lib/core/src/orch_memory_tools.cpp",
        "embedFailLabelReason(eerr);",
    ): "memory.archive: engine 2 has it behind memory.edit and the LAN server, the owner's",
    (
        "lib/harness/include/nimbus/harness/plain/head_gate.h",
        "why = orch::parkWords(provider.c_str(), v);",
    ): "headHeld: a routine's stored error and the log, the owner's",
    (
        "lib/core/src/orch_budget_text.cpp",
        "parkedWords(",
    ): "/budget's own table of causes: its access rule is by role (rbac.h)",
    (
        "src/agent/memory_subsystem.cpp",
        "nimbus::orch::refusalNotice(",
    ): "the owner's embeddings notice (notice::toOwner)",
    (
        "lib/harness/src/jobs.cpp",
        "*why = orch::parkWords(provider.c_str(), v);",
    ): "spawnSeamOpen: every reader passes accountWhy or ledgerMoved",
    (
        "lib/harness/src/jobs.cpp",
        ": (env_ref().reply[0] ? env_ref().reply : env_ref().error));",
    ): "fireResult, the job's hook event: the earlier engine's hooks",
    (
        "lib/harness/src/plain_connectors.cpp",
        "why = orch::kSpendFrozenError;",
    ): "connector_call: the owner writing now only (orch_action_rules)",
    ("lib/harness/src/vision_caption.cpp", "return closedWords(provider, v);"): "parkedWords itself",
    (
        "lib/harness/src/vision_caption.cpp",
        "r.words = closedWords(p, v);",
    ): "CaptionResult::words: notReadWords replaces them by the typed cause",
    (
        "lib/harness/src/vision_caption.cpp",
        "std::string words = orch::refusalNotice(",
    ): "the owner's billing notice (notifyOwner)",
    (
        "lib/harness/src/providers/wire.h",
        "return nimbus::orch::kSpendFrozenError;",
    ): "the wire's error text: the exchange's own line is chosen by class",
    ("lib/harness/src/providers/loop_common.cpp", "orch::kSpendFrozenError"): "the earlier loop's log line",
    ("src/agent/provider_gate.cpp", "return String(orch::parkWords(provider, v).c_str());"): "gate::words itself",
    (
        "src/agent/adapters/audio_tts.cpp",
        "setWhy(why, gate::words(prov.slug.c_str(), gv));",
    ): "a voice note's why: send marks every failure; speak is the owner's",
    (
        "src/agent/adapters/image_gen.cpp",
        "errOut = nimbus::orch::kSpendFrozenError;",
    ): "account = true beside it: files_subsystem.cpp marks the result",
    (
        "src/agent/adapters/image_gen.cpp",
        'errOut = gate::words("openai", gv);',
    ): "account = true beside it: files_subsystem.cpp marks the result",
    (
        "src/agent/adapters/image_vision.cpp",
        "l.detail = notReadWords(r, orchestrator::otherChat(chat));",
    ): "it is told whose chat the photo is in",
    (
        "src/agent/telegram.cpp",
        "notReadWords(r, agent::orchestrator::otherChat(m.chatId));",
    ): "it is told whose chat the photo is in",
    (
        "src/agent/adapters/url_fetch.cpp",
        "nimbus::orch::kSpendFrozenError;",
    ): "a download's reason: the chat gets its class line (fetch_notes.h fetchNote)",
    (
        "src/agent/files_subsystem.cpp",
        "nimbus::orch::kSpendFrozenError",
    ): "a download's reason: the chat gets its class line (fetch_notes.h fetchNote)",
    (
        "src/agent/orchestrator_plain.cpp",
        "out.error = nimbus::orch::kSpendFrozenError;",
    ): "a routine's stored error: the owner's page and tools",
    (
        "src/agent/memory_subsystem.cpp",
        "nimbus::orch::embedFailWords(",
    ): "the recall line of the earlier engine's prompt, the page's memory status",
}

# Tool results built from more than fixed words, per file: how many, and where their words come from.
LOCAL_FAILS: Dict[str, Tuple[int, str]] = {
    "lib/core/src/orch_calc_tool.cpp": (1, "the expression's own fault"),
    "lib/core/src/orch_file_tools.cpp": (42, "the arguments, the path rules and the card"),
    "lib/core/src/orch_memory_tools.cpp": (
        13,
        "memory.write, update, archive and edit: on engine 2 behind memory.edit, the owner's (setAdminOnly)",
    ),
    "lib/core/src/orch_models_tool.cpp": (1, "the query's own fault"),
    "lib/core/src/orch_notes.cpp": (10, "the arguments and the notebook file"),
    "lib/core/src/orch_openq_tools.cpp": (2, "the arguments"),
    "lib/core/src/orch_prefs_tools.cpp": (4, "the arguments and the rules file"),
    "lib/core/src/orch_result_store.cpp": (1, "the result's name"),
    "lib/core/src/orch_schedule_tool.cpp": (8, "the arguments and the schedule files"),
    "lib/core/src/orch_tool_groups.cpp": (3, "the router's own arguments"),
    "lib/core/src/orch_tool_registry.cpp": (5, "the access rules' lines and the arguments"),
    "lib/harness/include/nimbus/harness/plain/chat_skill_tools.h": (2, "the skill's text and the card"),
    "lib/harness/src/plain_agents.cpp": (1, "the job's id"),
    "lib/harness/src/plain_history.cpp": (1, "memory.edit: the owner's (setAdminOnly)"),
    "src/agent/connectors.cpp": (5, "the owner's connected tool servers: the owner writing now only"),
    "src/agent/files_subsystem.cpp": (
        10,
        "the arguments, the card, and a picture's error with no account in it (failAccount beside it)",
    ),
    "src/agent/memory_subsystem.cpp": (5, "the docs' ids and the people list"),
    "src/agent/pdf_tool.cpp": (2, "the document and the card"),
    "src/agent/tools_plain_device.h": (8, "the settings table's reasons"),
    "src/agent/tools_plain_files.cpp": (4, "the arguments and the paths"),
    "src/agent/tools_plain_send.h": (1, "speak: the owner's (orch_action_rules)"),
    "src/sfx/music.cpp": (1, "the track's name"),
}

FAIL = re.compile(r"\bToolResult::fail\s*\(")
FIXED = re.compile(r"^\s*(\"\"|(\w+::)*k[A-Z]\w*|(\w+::)*\w*[tT]exts?::\w+|\s|\+|std::string\b|\(|\)|,)*\s*$")


class Finding(NamedTuple):
    path: str
    line: int
    rule: str


def marker_reason(raw: List[str], n: int) -> "str | None":
    for k in (n - 1, n - 2):
        if 0 <= k < len(raw):
            m = MARKER.search(raw[k])
            if m:
                return (m.group(1) or "").strip()
    return None


def statement(code: List[str], n: int) -> str:
    """Line n with the lines of its statement before it (at most 6), so a call split over lines is one text."""
    first = n
    while first > 1 and n - first < 6 and not re.search(r"[;{}]\s*$", code[first - 2]):
        first -= 1
    return "\n".join(code[first - 1 : n])


def known(path: str, raw: str) -> bool:
    return any(path == p and part in raw for (p, part) in KNOWN)


def scan_makers(path: str, src: str) -> Iterator[Finding]:
    raw = src.split("\n")
    code = blank_comments_and_strings(src).split("\n")
    e1 = engine1_lines(raw)
    for n, line in enumerate(code, 1):
        if n in e1 or not MAKERS.search(line) or is_declaration(line):
            continue
        reason = marker_reason(raw, n)
        if reason == "":
            yield Finding(path, n, "an account-words marker with no reason")
        elif reason is None and not MARKED.search(statement(code, n)) and not known(path, raw[n - 1]):
            yield Finding(
                path,
                n,
                "the owner's account state with no mark (failAccount, accountWhy, notReadWords' chat, accountWords)",
            )


def is_declaration(line: str) -> bool:
    """A declaration or definition of a maker itself: a type and nothing else before its name."""
    head = line[: MAKERS.search(line).start()]
    return bool(
        re.match(r"^\s*((static|inline|constexpr|const)\s+)*(std::string|String|char)[\s*&]+(const\s+)?$", head)
    )


def argument(code: str, at: int) -> str:
    """The text between the '(' before `at` and its match."""
    depth, i = 1, at
    while i < len(code) and depth:
        depth += {"(": 1, ")": -1}.get(code[i], 0)
        i += 1
    return code[at : i - 1]


def built_fails(src: str) -> List[int]:
    """The lines of the ToolResult::fail calls whose text is more than fixed words."""
    raw = src.split("\n")
    code = blank_comments_and_strings(src)
    e1 = engine1_lines(raw)
    out = []
    for m in FAIL.finditer(code):
        n = code.count("\n", 0, m.start()) + 1
        arg = re.sub(r"\"[^\"]*\"", '""', argument(code, m.end()))
        if n in e1 or FIXED.match(arg) or marker_reason(raw, n):
            continue
        out.append(n)
    return out


def scan_fails(path: str, src: str) -> Iterator[Finding]:
    lines = built_fails(src)
    allowed = LOCAL_FAILS.get(path, (0, ""))[0]
    if len(lines) > allowed:
        yield Finding(
            path,
            lines[-1],
            f"{len(lines)} tool results built from more than fixed words, {allowed} looked at: failAccount when a "
            "service's answer or an account's state can be in it, else LOCAL_FAILS",
        )
    elif len(lines) < allowed:
        yield Finding(
            path, 1, f"{len(lines)} tool results built from more than fixed words, LOCAL_FAILS says {allowed}: lower it"
        )


def scan(roots=ROOTS) -> List[Finding]:
    skip = engine1_files()
    out: List[Finding] = []
    for path in walk(roots):
        rel = os.path.relpath(path, REPO)
        if rel in skip or "/minimp3/" in rel or "docs_pack" in rel:
            continue
        with open(path, encoding="utf-8", errors="replace") as f:
            src = f.read()
        out.extend(scan_makers(rel, src))
        out.extend(scan_fails(rel, src))
    return out


def stale(roots=ROOTS) -> List[str]:
    """KNOWN entries whose line is gone: the table never outlives the code."""
    left = []
    for path, part in KNOWN:
        try:
            with open(os.path.join(REPO, path), encoding="utf-8") as f:
                if part in f.read():
                    continue
        except OSError:
            pass
        left.append(f"{path}: {part}")
    return left


def main(argv=None) -> int:
    found = scan()
    for f in found:
        print(f"{f.path}:{f.line}: {f.rule}")
    for s in stale():
        print(f"KNOWN names a line that is gone: {s}")
    if found or stale():
        print("account words: the state of the owner's accounts can reach another chat (lane E2-SML2)")
        return 1
    print("account words: every place that makes them marks them")
    return 0


if __name__ == "__main__":
    sys.exit(main())
