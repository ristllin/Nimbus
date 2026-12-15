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
  --sources   (no image; CI's gate-logic job): the thread_local and __thread declarations in src/, lib/ and
              include/ are exactly the four known names. Any other fails, whatever its size: a new one that
              fits the 6 B of padding costs nothing today and the next one costs 16 B on every task.
  images      the symbols `_thread_local_start` and `_thread_local_end`, read with the toolchain's nm, of
              each ELF: the block must be at most 16 B. With --elf, the ELFs named (the build and release
              jobs, on the ELF they just built). With no argument (run_gate.py), every product env
              (check_image_size.PRODUCT_ENVS) must be built and carry HEAD's clean build id
              (check_image_size.built_from, the image gate's rule): a missing env or a stale image fails.
No ELF, or an ELF without the two symbols, fails: the gate never passes vacuously.

Usage:
    python3 tools/release_gate/check_tls_block.py --sources
    python3 tools/release_gate/check_tls_block.py                 # every product env, built from HEAD
    python3 tools/release_gate/check_tls_block.py --elf <firmware.elf> [--elf ...]
Exit 0 = clean; 1 = a new thread-local, a larger block, missing symbols, a missing or stale image, or no nm.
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
SOURCE_EXT = (".c", ".cc", ".cpp", ".h", ".hpp", ".inc", ".ipp")
WHY = (
    "device code declares no new thread_local or __thread: the thread-local block comes off every task's stack, "
    "the framework's 1 KB tasks included (Notifier mode crash-looped on the ipc0 canary for one 4-byte count, "
    "15 Dec 2026; AGENTS.md section 4)"
)

_COMMENT_OR_STRING = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
_KEYWORD = re.compile(r"\b(?:thread_local|__thread)\b")
_IDENT = re.compile(r"[A-Za-z_]\w*")


def code_only(text: str) -> str:
    """The text with comments and string or character literals blanked (newlines kept, so lines still count)."""
    return _COMMENT_OR_STRING.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def declared_names(text: str) -> "list[tuple[int, str]]":
    """(line, name) of each thread_local or __thread declaration; name '?' when it cannot be read."""
    code = code_only(text)
    out = []
    for m in _KEYWORD.finditer(code):
        line = code.count("\n", 0, m.start()) + 1
        rest = code[m.end() :]
        stop = re.search(r"[=;{(\[]", rest)
        decl = rest[: stop.start()] if stop else rest
        idents = _IDENT.findall(decl)
        out.append((line, idents[-1] if idents else "?"))
    return out


def check_sources(root: str = REPO) -> "tuple[bool, list[str]]":
    found, bad = [], []
    for d in SOURCE_DIRS:
        for dirpath, _, files in os.walk(os.path.join(root, d)):
            for f in sorted(files):
                if not f.endswith(SOURCE_EXT):
                    continue
                path = os.path.join(dirpath, f)
                with open(path, encoding="utf-8", errors="replace") as fh:
                    for line, name in declared_names(fh.read()):
                        rel = os.path.relpath(path, root)
                        found.append(name)
                        if name not in KNOWN:
                            bad.append(f"{rel}:{line}: thread-local '{name}' is not one of the known four: {WHY}")
    missing = sorted(KNOWN - set(found))
    msgs = bad + [f"known thread-local '{n}' not found: update KNOWN and the baseline text" for n in missing]
    if not msgs:
        msgs = [f"the thread-local declarations are the known four ({', '.join(sorted(KNOWN))})"]
    return not bad and not missing, msgs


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


def product_elfs(repo: str, build_id: "str | None") -> "tuple[list[str], list[str]]":
    """(the product envs' ELFs, problems): each env built, from HEAD's clean build id."""
    elfs, problems = [], []
    if build_id is None:
        return [], ["no git build id for HEAD (tools/git_version.py's describe): cannot tie an image to HEAD"]
    for env in check_image_size.PRODUCT_ENVS:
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


def run_images(named: "list[str] | None") -> int:
    elfs, problems = (named, []) if named else product_elfs(REPO, check_image_size.git_build_id(REPO))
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
    ap.add_argument("--elf", action="append", help="a firmware.elf to read (default: every product env at HEAD)")
    args = ap.parse_args(argv)
    return run_sources() if args.sources else run_images(args.elf)


if __name__ == "__main__":
    sys.exit(main())
