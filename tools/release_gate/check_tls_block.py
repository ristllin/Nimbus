#!/usr/bin/env python3
"""Release gate: no new thread-local storage in device code, and every image's thread-local block at its baseline.

FreeRTOS on the ESP32-S3 takes the image's thread-local block (from _thread_local_start to _thread_local_end:
every `thread_local` and `__thread` variable of the image) off the top of EVERY task's stack when the task
starts, rounded up to 16 B (framework-espidf port.c: ALIGNUP(16, _thread_local_end - _thread_local_start)).
The framework's 1 KB tasks pay it too: the idle tasks and ipc0/ipc1 (CONFIG_ESP_IPC_TASK_STACK_SIZE=1024).
Lane E2-M1's round-3 `thread_local` refusal count grew the block from 0x10 to 0x14 (32 B after the rounding),
and Notifier mode crash-looped at every boot on the ipc0 stack canary (15 Dec 2026).

The baseline is 16 B: four thread_locals in lib/, two 1-byte enums (orch_connector_grant.cpp t_grant,
orch_model_defaults.cpp t_turnRole) and two 4-byte values (orch_episodic_log.cpp t_cardReads,
providers/model_override.cpp t_pin): 10 B of data, padded to 16 B by their alignment. Raising it needs a bench
reading of the 1 KB tasks' free stack (ipc0, ipc1, IDLE0, IDLE1) in both modes.

Two halves:
  --sources   (no image; CI's gate-logic job, run_gate): the thread_local, __thread and _Thread_local
              declarations in src/, lib/ and include/ define each of the four known names exactly once (an
              `extern` declaration beside it is allowed) and nothing else: another name, a second definition
              of a known name, or a declarator list with an unknown name fails, whatever its size (a new one
              that fits the 6 B of padding costs nothing today and the next one costs 16 B on every task).
  images      the symbols `_thread_local_start` and `_thread_local_end`, read with the toolchain's nm, of
              each ELF: the block must be at most 16 B. With --elf, the ELFs named (checks.yml's build job,
              release.yml's per-variant loop and tools/build_all.sh, each on the ELF it just built, flag rows
              included). With --envs (run_gate.py: the envs its image gates require in that run), each env
              must be built and carry HEAD's clean build id (check_image_size.built_from, the image gate's
              rule): a missing env or a stale image fails.
No ELF, or an ELF without the two symbols, fails: the gate never passes vacuously.

Usage:
    python3 tools/release_gate/check_tls_block.py --sources
    python3 tools/release_gate/check_tls_block.py --envs esp32s3,esp32s3-cyd,esp32s3-e2   # built from HEAD
    python3 tools/release_gate/check_tls_block.py --elf <firmware.elf> [--elf ...]
Exit 0 = clean; 1 = a new or second thread-local, a larger block, missing symbols, a missing or stale image, or no nm.
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_image_size  # noqa: E402  (PRODUCT_ENVS, built_from, git_build_id: the image gate's rules)

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BASELINE_BYTES = 16
START, END = "_thread_local_start", "_thread_local_end"
KNOWN = {"t_grant", "t_cardReads", "t_turnRole", "t_pin"}
SOURCE_DIRS = ("src", "lib", "include")
SOURCE_EXT = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".inc", ".ino", ".ipp", ".tcc")
WHY = (
    "device code declares no new thread_local or __thread: the thread-local block comes off every task's stack, "
    "the framework's 1 KB tasks included (Notifier mode crash-looped on the ipc0 canary for one 4-byte count, "
    "15 Dec 2026; AGENTS.md section 4)"
)

_COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
_KEYWORD = re.compile(r"\b(?:thread_local|__thread|_Thread_local)\b")
_IDENT = re.compile(r"[A-Za-z_]\w*")


def code_only(text: str) -> str:
    """The text with comments and string or character literals blanked (newlines kept, so lines still count)."""
    return _COMMENT_OR_STRING.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def _top_level_split(text: str) -> "list[str]":
    """Split a declarator list on the commas outside (), [], {} and <>."""
    parts, depth, cur = [], 0, []
    for ch in text:
        if ch in "([{<":
            depth += 1
        elif ch in ")]}>":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    parts.append("".join(cur))
    return parts


def declarations(text: str) -> "list[tuple[int, str, bool]]":
    """(line, name, is_extern) of each name a thread_local, __thread or _Thread_local declaration declares; a
    declarator list gives one row per name, '?' for one that cannot be read."""
    code = code_only(text)
    out = []
    for m in _KEYWORD.finditer(code):
        line = code.count("\n", 0, m.start()) + 1
        start = max(code.rfind(c, 0, m.start()) for c in ";{}") + 1
        is_extern = (
            re.search(r"\bextern\b", code[start : m.start()] + code[m.end() : code.find(";", m.end())]) is not None
        )
        end = code.find(";", m.end())
        stmt = code[m.end() : end if end >= 0 else len(code)]
        first = True
        for part in _top_level_split(stmt):
            stop = re.search(r"[=({\[]", part)
            decl = part[: stop.start()] if stop else part
            idents = [i for i in _IDENT.findall(decl) if i not in ("const", "volatile", "static", "extern")]
            if not first and not idents:
                continue
            out.append((line, idents[-1] if idents else "?", is_extern))
            first = False
    return out


def declared_names(text: str) -> "list[tuple[int, str]]":
    return [(line, name) for line, name, _ in declarations(text)]


def check_sources(root: str = REPO) -> "tuple[bool, list[str]]":
    defined: "dict[str, list[str]]" = {}
    bad = []
    for d in SOURCE_DIRS:
        for dirpath, _, files in os.walk(os.path.join(root, d)):
            for f in sorted(files):
                if not f.endswith(SOURCE_EXT):
                    continue
                path = os.path.join(dirpath, f)
                rel = os.path.relpath(path, root)
                with open(path, encoding="utf-8", errors="replace") as fh:
                    for line, name, is_extern in declarations(fh.read()):
                        if name not in KNOWN:
                            bad.append(f"{rel}:{line}: thread-local '{name}' is not one of the known four: {WHY}")
                        elif not is_extern:
                            defined.setdefault(name, []).append(f"{rel}:{line}")
    for name in sorted(KNOWN):
        at = defined.get(name, [])
        if len(at) > 1:
            bad.append(f"thread-local '{name}' is defined {len(at)} times ({', '.join(at)}): one each: {WHY}")
        elif not at:
            bad.append(f"known thread-local '{name}' not found: update KNOWN and the baseline text")
    if not bad:
        return True, [f"the thread-local definitions are the known four, once each ({', '.join(sorted(KNOWN))})"]
    return False, bad


def find_nm() -> "str | None":
    hits = glob.glob(os.path.expanduser("~/.platformio/packages/toolchain-*/bin/xtensa-esp32s3-elf-nm"))
    return hits[0] if hits else None


def tls_size(nm_text: str) -> "int | None":
    """End minus start from nm's output, or None when either symbol is missing."""
    addr = {}
    for line in nm_text.splitlines():
        bits = line.split()
        if len(bits) == 3 and bits[2] in (START, END):
            try:
                addr[bits[2]] = int(bits[0], 16)
            except ValueError:
                return None
    if START not in addr or END not in addr:
        return None
    return addr[END] - addr[START]


def judge(name: str, nm_text: str, baseline: int = BASELINE_BYTES) -> "tuple[bool, str]":
    size = tls_size(nm_text)
    if size is None:
        return False, f"{name}: no {START}/{END} symbols: not a device image"
    if size < 0 or size > baseline:
        return False, f"{name}: thread-local block {size} B (0x{size:x}) is over the baseline {baseline} B: {WHY}"
    return True, f"{name}: thread-local block {size} B (0x{size:x}), baseline {baseline} B"


def env_elfs(repo: str, envs: "list[str]", build_id: "str | None") -> "tuple[list[str], list[str]]":
    """(the envs' ELFs, problems): each env built, from HEAD's clean build id (the image gate's rule)."""
    elfs, problems = [], []
    if build_id is None:
        return [], ["no git build id for HEAD (tools/git_version.py's describe): cannot tie an image to HEAD"]
    if not envs:
        return [], ["no env named: nothing would be read"]
    for env in envs:
        env_dir = os.path.join(repo, ".pio", "build", env)
        stale = check_image_size.built_from(env_dir, build_id)
        if stale:
            problems.append(f"{env}: {stale}")
        else:
            elfs.append(os.path.join(env_dir, "firmware.elf"))
    return elfs, problems


def run_sources() -> int:
    ok, msgs = check_sources()
    for m in msgs:
        print(f"[gate:tls-block] {'ok' if ok else '!!'} {m}")
    print(f"[gate:tls-block] {'PASS' if ok else 'FAIL'} sources")
    return 0 if ok else 1


def read_elf(nm: str, elf: str) -> "tuple[bool, str]":
    name = os.path.basename(os.path.dirname(elf))
    if not os.path.exists(elf):
        return False, f"{name}: {elf} not found"
    return judge(name, subprocess.run([nm, elf], capture_output=True, text=True).stdout)


def run_images(named: "list[str] | None", envs: "list[str] | None") -> int:
    if named:
        elfs, problems = named, []
    else:
        elfs, problems = env_elfs(REPO, envs or [], check_image_size.git_build_id(REPO))
    for p in problems:
        print(f"[gate:tls-block] !! {p}")
    nm = find_nm()
    if not nm:
        print("[gate:tls-block] FAIL: xtensa-esp32s3-elf-nm not found (build the firmware once to fetch the toolchain)")
        return 1
    ok_all = bool(elfs) and not problems
    for elf in elfs:
        ok, msg = read_elf(nm, elf)
        ok_all = ok_all and ok
        print(f"[gate:tls-block] {'ok' if ok else '!!'} {msg}")
    print(f"[gate:tls-block] {'PASS' if ok_all else 'FAIL'} ({len(elfs)} image(s) read)")
    return 0 if ok_all else 1


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description="Release gate: thread-local storage in device code and images")
    ap.add_argument("--sources", action="store_true", help="check the declarations in src/, lib/, include/ only")
    ap.add_argument("--elf", action="append", help="a firmware.elf to read, as built")
    ap.add_argument("--envs", help="comma-separated envs: each must be built from HEAD (run_gate)")
    args = ap.parse_args(argv)
    if not args.sources and not args.elf and not args.envs:
        ap.error("name --sources, --elf or --envs: the gate never passes vacuously")
    if args.sources:
        return run_sources()
    return run_images(args.elf, [e for e in (args.envs or "").split(",") if e])


if __name__ == "__main__":
    sys.exit(main())
