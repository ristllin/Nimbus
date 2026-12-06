#!/usr/bin/env python3
"""check_card_recovery_wrap.py - the card recovery's link-time wrap is live (lane E2-Z57).

The card recovery of SPI-card boards (src/sys/card_recovery_spi.cpp) learns the SD driver's SPIClass by wrapping the
framework's sdcard_init at link time (platformio.ini [s3] card_recovery_flags). A framework update that renames or
retypes sdcard_init changes its mangled name: the wrap's __real_ call then has no definition and the link fails. What
the link cannot see is a framework that keeps sdcard_init but stops calling it from SD.begin: the wrap would then never
run and the recovery would have no bus. This check reads the built ELF: the wrap and the real function are both there,
and SD.begin calls the wrap.

Usage:
    python3 tools/release_gate/check_card_recovery_wrap.py [--elf <firmware.elf> ...]
    (default: .pio/build/{esp32s3,esp32s3-e1,esp32s3-e2,test-e2}/firmware.elf that exist)
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
REAL = "_Z11sdcard_inithP8SPIClassi"
WRAP = "__wrap_" + REAL
BEGIN = "_ZN2fs4SDFS5beginEhR8SPIClassmPKchb"
DEFAULT_ENVS = ("esp32s3", "esp32s3-e1", "esp32s3-e2", "test", "test-e1", "test-e2")
REQUIRED_ENVS = ("esp32s3-e2", "test-e2")  # run_gate.py's E2_REQUIRED on the classic board


def tool(name: str) -> str:
    base = os.path.expanduser("~/.platformio/packages")
    hits = glob.glob(f"{base}/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-{name}") or sorted(
        glob.glob(f"{base}/toolchain-xtensa-esp*/bin/xtensa-esp32s3-elf-{name}")
    )
    if not hits:
        raise FileNotFoundError(f"xtensa-esp32s3-elf-{name} not found (PlatformIO's Xtensa toolchain)")
    return hits[0]


def symbols(nm_text: str) -> dict:
    out = {}
    for line in nm_text.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            out[parts[2]] = int(parts[0], 16)
    return out


def begin_calls(objdump_text: str, target: int) -> bool:
    """True when the disassembly calls the target address (call8 / callx after an l32r of it)."""
    hexaddr = f"{target:x}"
    return any(re.search(rf"\b{hexaddr}\b", ln) for ln in objdump_text.splitlines())


def check(elf: str) -> "list[str]":
    if not os.path.exists(elf):
        return ["the image is not built (build it first: a missing image fails this check)"]
    syms = symbols(subprocess.run([tool("nm"), elf], capture_output=True, text=True, check=True).stdout)
    errs = []
    if REAL not in syms:
        errs.append(f"{REAL} (the framework's sdcard_init) is not in the image")
    if WRAP not in syms:
        errs.append(f"{WRAP} is not in the image: the card recovery's wrap is not linked")
    if BEGIN not in syms:
        errs.append(f"{BEGIN} (SD.begin) is not in the image")
    if errs:
        return errs
    start = syms[BEGIN]
    dis = subprocess.run(
        [tool("objdump"), "-d", f"--start-address={start:#x}", f"--stop-address={start + 0x400:#x}", elf],
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    if not begin_calls(dis, syms[WRAP]):
        errs.append(
            "SD.begin does not call the card recovery's wrap of sdcard_init: the driver's bus would never be learned"
        )
    return errs


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--elf", action="append", help="a firmware.elf to check (repeatable)")
    args = ap.parse_args(argv)
    # Without --elf (run_gate.py): the classic board's engine-2 images must be built, the others are checked when built.
    elfs = args.elf or [
        p
        for e, p in ((e, os.path.join(REPO, ".pio", "build", e, "firmware.elf")) for e in DEFAULT_ENVS)
        if e in REQUIRED_ENVS or os.path.exists(p)
    ]
    if not elfs:
        print("FAIL card recovery wrap: no SPI-card image is built")
        return 1
    ok = True
    for elf in elfs:
        errs = check(elf)
        if errs:
            ok = False
            for e in errs:
                print(f"FAIL card recovery wrap: {elf}: {e}")
        else:
            print(f"PASS card recovery wrap: {elf}: SD.begin calls the wrap of sdcard_init")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
