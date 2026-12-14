#!/usr/bin/env python3
"""check_task_ends.py - no worker task deletes itself, and no task function simply returns (lane E2-M1).

A FreeRTOS task that deletes itself (vTaskDelete(NULL)) is cleaned up later by the idle task, on the idle task's own
1 KB stack: its thread-local deletion callbacks run there (pthread's key destructors, lwIP's per-thread semaphore for
any task that used a socket). That overflowed IDLE0 on the bench (crash c1efeadf, 14 Dec 2026). A worker now ends with
nimbus::sysreap::endThisTask() (src/sys/task_reaper.cpp): it parks, and the main loop deletes it on its own stack.

Rules, over src/ and lib/ (C and C++ sources), final round (Ruling 221 D):
  A. No vTaskDelete or vTaskDeleteWithCaps call at all outside src/sys/task_reaper.cpp. This is the rule the defect
     needs: a task deleting itself (by NULL or by its own handle) is cleaned up by the idle task. It holds for every
     form the text can show.
  C. No pthread_create and no std::thread (their tasks end by deleting themselves inside the pthread layer).
  B. Best effort, a text check: every task function (the first argument of any xTaskCreate* form, or of the OTA
     spawner routeOtaJob) is a plain name defined in the same file (a lambda, &fn, A::fn or an expression fails), has
     no return of its own (one inside a nested lambda or local class is not its own), and either ends with
     endThisTask(); as its last statement or is an endless loop (for (;;), while (true), while (1), do { } while (1))
     that no break of its own leaves (one inside a switch or an inner loop does not). It cannot see a return hidden
     behind a macro or a function the task calls, or a task a library starts (the IDF main task, solide-drivers'
     lbPlayTask). A task function that does return is caught at run time anyway: the port's task wrapper logs its
     name and aborts (framework-espidf 5.5.4, FreeRTOS-Kernel/portable/xtensa/port.c:140-143, vPortTaskWrapper),
     loud at once and never an idle-task clean-up.
Exit 0 and one line per task function checked; 1 with the offenders.
"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
REAPER = "src/sys/task_reaper.cpp"
DELETE = re.compile(r"\bvTaskDelete\w*\s*\(")
CREATE = re.compile(r"\b(?:xTaskCreate\w*|routeOtaJob)\s*\(\s*([^,()]*(?:\([^()]*\))?[^,]*?)\s*,")
THREADS = re.compile(r"\bpthread_create\s*\(|\bstd::thread\b|\bstd::jthread\b")
NAME = re.compile(r"^[A-Za-z_]\w*$")
# The one indirect spawn the guard knows: the OTA spawner creates the task routeOtaJob was given (src/sys/ota_update.cpp
# spawnOta: xTaskCreate(c->fn, ...)); every routeOtaJob call names its function and is checked by rule B, and the
# spawner's own definition (its parameter "TaskFunction_t fn") is not a call.
INDIRECT = {("src/sys/ota_update.cpp", "c->fn"), ("src/sys/ota_update.cpp", "TaskFunction_t fn")}
ENDLESS = re.compile(r"for\s*\(\s*;\s*;\s*\)|while\s*\(\s*(?:true|1)\s*\)|\bdo\b")
SOURCE_EXT = (".c", ".cc", ".cpp", ".h", ".hpp")


def strip_comments(code: str) -> str:
    """The code without its comments and with every string and character literal blanked (a "/*" or a call written
    inside one is neither a comment nor a call)."""
    out, i, n = [], 0, len(code)
    while i < n:
        c = code[i]
        if c in "\"'":
            j = i + 1
            while j < n and code[j] != c and code[j] != "\n":
                j += 2 if code[j] == "\\" else 1
            out.append(c + " " * max(0, j - i - 1) + (code[j] if j < n else ""))  # the literal's text blanked
            i = j + 1
        elif code.startswith("//", i):
            j = code.find("\n", i)
            i = n if j < 0 else j
        elif code.startswith("/*", i):
            j = code.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * code.count("\n", i, j))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def block_end(code: str, open_at: int) -> int:
    """The index just past the brace that closes the one at `open_at`."""
    depth, i = 1, open_at + 1
    while i < len(code) and depth:
        depth += {"{": 1, "}": -1}.get(code[i], 0)
        i += 1
    return i


def body_of(code: str, name: str) -> "str | None":
    m = re.search(
        r"\bvoid\s+(?:IRAM_ATTR\s+)?" + re.escape(name) + r"\s*\(\s*void\s*\*[^)]*\)\s*(?:noexcept\s*)?\{", code
    )
    if not m:
        return None
    end = block_end(code, m.end() - 1)
    return code[m.end() : end - 1]


def without_blocks(code: str, head: str) -> str:
    """`code` with every block that opens right after a match of `head` blanked (braces kept)."""
    out, i = code, 0
    while True:
        m = re.compile(head).search(out, i)
        if not m:
            return out
        open_at = m.end() - 1
        end = block_end(out, open_at)
        out = out[: open_at + 1] + " " * (end - open_at - 2) + out[end - 1 :]
        i = open_at + 1


LAMBDA = r"\]\s*(?:\([^()]*\))?\s*(?:mutable\s*)?(?:noexcept\s*)?(?:->\s*[\w:<>,\s*&]+?\s*)?\{"
LOCAL_CLASS = r"\b(?:class|struct)\s+\w*\s*(?::[^{;]*)?\{"
INNER_LOOP = r"\b(?:switch|for|while)\s*\([^()]*(?:\([^()]*\)[^()]*)*\)\s*\{|\bdo\s*\{"


def endless_loop_ok(own: str) -> bool:
    """The body's last statement is an endless loop that no break of its own leaves."""
    for m in ENDLESS.finditer(own):
        rest = own[m.end() :].lstrip()
        if not rest.startswith("{"):
            continue
        open_at = own.index("{", m.end())
        end = block_end(own, open_at)
        loop_body = own[open_at + 1 : end - 1]
        tail = own[end:].strip()
        if tail and not re.fullmatch(r"while\s*\(\s*(?:true|1)\s*\)\s*;", tail):  # do { } while (1);
            continue
        inner = without_blocks(loop_body, INNER_LOOP)  # a break in a switch or an inner loop is not the loop's
        if not re.search(r"\bbreak\b", inner):
            return True
    return False


def task_end_ok(body: str) -> bool:
    own = without_blocks(without_blocks(body, LAMBDA), LOCAL_CLASS)  # what nested lambdas and classes return is theirs
    if re.search(r"\breturn\b", own):
        return False
    if re.search(r"(?:nimbus::sysreap::)?endThisTask\s*\(\s*\)\s*;\s*$", own.strip()):
        return True
    return endless_loop_ok(own)


def check_source(path: str, code: str) -> "tuple":
    """(offender lines, the task functions checked) for one file."""
    code = strip_comments(code)
    bad, checked = [], []

    def line(at: int) -> int:
        return code.count("\n", 0, at) + 1

    if path != REAPER:
        for m in DELETE.finditer(code):
            bad.append(f"{path}:{line(m.start())}: deletes a task outside the reaper ({m.group(0).strip()})")
    for m in THREADS.finditer(code):
        bad.append(f"{path}:{line(m.start())}: a pthread or std::thread task ({m.group(0).strip()})")
    for arg in sorted(set(a.strip() for a in CREATE.findall(code))):
        if (path, arg) in INDIRECT:
            continue
        if not NAME.match(arg):
            bad.append(f"{path}: a task created with {arg!r}: not a plain function name the guard can read")
            continue
        name = arg
        body = body_of(code, name)
        if body is None:
            bad.append(f"{path}: task function {name} is not defined in this file")
        elif not task_end_ok(body):
            bad.append(f"{path}: task function {name} returns, or neither ends with endThisTask(); nor loops for ever")
        else:
            checked.append(f"{path}:{name}")
    return bad, checked


def sources(root: str):
    for top in ("src", "lib"):
        for d, _, files in os.walk(os.path.join(root, top)):
            for f in files:
                if f.endswith(SOURCE_EXT) and "docs_pack" not in f:
                    p = os.path.join(d, f)
                    yield os.path.relpath(p, root), p


def main(argv=None, root: str = REPO) -> int:
    bad, checked = [], []
    for rel, p in sources(root):
        with open(p, encoding="utf-8", errors="replace") as fh:
            b, c = check_source(rel, fh.read())
        bad += b
        checked += c
    for c in checked:
        print(f"[gate:task-ends] ok {c}")
    for b in bad:
        print(f"[gate:task-ends] FAIL {b}")
    print(f"[gate:task-ends] {'GREEN' if not bad else 'RED'}: {len(checked)} task functions checked")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
