#!/usr/bin/env python3
"""Release gate: the thread-local storage block of every built device image stays at its baseline.

FreeRTOS on the ESP32-S3 copies the image's thread-local block (from _thread_local_start to
_thread_local_end, every `thread_local` and `__thread` variable of the image) onto the top of EVERY task's
stack when the task starts (aligned: 0x14 took 32 B). The framework's 1 KB tasks pay it too: the idle tasks and
ipc0/ipc1 (CONFIG_ESP_IPC_TASK_STACK_SIZE=1024). Lane E2-M1's round-3 `thread_local` refusal count grew the
block from 0x10 to 0x14 (32 B after rounding), and Notifier mode crash-looped at every boot on the ipc0
stack canary (15 Dec 2026). Device code declares no new thread_local; this check fails any image whose
block is larger than the baseline.

The baseline is 16 B: four 4-byte thread_locals in lib/ (orch_connector_grant.cpp t_grant,
orch_episodic_log.cpp t_cardReads, orch_model_defaults.cpp t_turnRole, providers/model_override.cpp t_pin).
Raising it needs a bench reading of the 1 KB tasks' free stack (ipc0, ipc1, IDLE0, IDLE1) in both modes.

It reads the two linker symbols `_thread_local_start` and `_thread_local_end` with the toolchain's nm from
each .pio/build/<env>/firmware.elf (native excluded). No ELF, or an ELF without the two symbols, fails: the
gate never passes vacuously.

Usage:
    python3 tools/release_gate/check_tls_block.py                 # every built device env
    python3 tools/release_gate/check_tls_block.py --elf <firmware.elf> [--elf ...]
Exit 0 = every image at or under the baseline; 1 = a larger block, missing symbols, no image or no nm.
"""

from __future__ import annotations

import argparse
import glob
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BASELINE_BYTES = 16
START, END = "_thread_local_start", "_thread_local_end"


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
        return False, (
            f"{name}: thread-local block {size} B (0x{size:x}) is over the baseline {baseline} B: it comes off every "
            "task's stack, the 1 KB framework tasks included; remove the new thread_local"
        )
    return True, f"{name}: thread-local block {size} B (0x{size:x}), baseline {baseline} B"


def built_elfs(repo: str = REPO) -> "list[str]":
    out = []
    for elf in sorted(glob.glob(os.path.join(repo, ".pio", "build", "*", "firmware.elf"))):
        if os.path.basename(os.path.dirname(elf)) != "native":
            out.append(elf)
    return out


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description="Release gate: the thread-local block of every device image")
    ap.add_argument("--elf", action="append", help="a firmware.elf to read (default: every built device env)")
    args = ap.parse_args(argv)
    elfs = args.elf or built_elfs()
    if not elfs:
        print("[gate:tls-block] FAIL: no built device image (.pio/build/<env>/firmware.elf)")
        return 1
    nm = find_nm()
    if not nm:
        print("[gate:tls-block] FAIL: xtensa-esp32s3-elf-nm not found (build the firmware once to fetch the toolchain)")
        return 1
    ok_all = True
    for elf in elfs:
        name = os.path.basename(os.path.dirname(elf))
        if not os.path.exists(elf):
            ok, msg = False, f"{name}: {elf} not found"
        else:
            text = subprocess.run([nm, elf], capture_output=True, text=True).stdout
            ok, msg = judge(name, text)
        ok_all = ok_all and ok
        print(f"[gate:tls-block] {'ok' if ok else '!!'} {msg}")
    print(f"[gate:tls-block] {'PASS' if ok_all else 'FAIL'} ({len(elfs)} image(s))")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
