"""platformio extra_scripts - link an engine-2 image without the unwind entries of functions it does not carry.

A C++ exception finds its way up the stack through .eh_frame, one entry for each function. --gc-sections drops the code
nothing calls, and the linker then drops the entries of that code too, but only when it writes an output section that is
itself named .eh_frame. The prebuilt core's sections.ld puts the entries inside .flash.rodata, so every dropped function
left its entry behind with the address 0: about 200 KB of each image (lanes E2-SIZE1 and E2-SIZ2), read by nobody.

This script links with a copy of that sections.ld in which .eh_frame is an output section of its own, right behind
.flash.rodata in the same flash segment. The package is not changed. What the program reads stays: __eh_frame still marks
the first entry, the closing zero follows the last one, and the thread-local block stays inside .flash.rodata, where
FreeRTOS computes its offset from (port.c, _flash_rodata_start).

Fails closed: another sections.ld than the one this was written for stops the build, a gap between the two sections stops
the link (the bootloader maps one data segment), and after each build check() reads the finished image: one entry for
each function, and one data segment that holds the whole table. By hand:

    python3 tools/unwind_tables.py .pio/build/<env>/firmware.elf .pio/build/<env>/firmware.bin

Engine 1 (the way back) and the bring-up sketches link with the package's own script.
"""

from __future__ import annotations

import os
import re
import struct
import sys

SCRIPT = "sections.ld"

# The table inside .flash.rodata: the mark, the entries, the comment on the terminator, the terminator.
TABLE = re.compile(
    r"[ \t]*\. = ALIGN\(4\);[ \t]*\n[ \t]*__eh_frame = ABSOLUTE\(\.\);[ \t]*\n"
    r"[ \t]*KEEP\(\*\(\.eh_frame\)\)[ \t]*\n(?:[ \t]*/\*(?:(?!\*/).)*\*/[ \t]*\n)?[ \t]*LONG\(0\);[ \t]*\n",
    re.S,
)
# The end of .flash.rodata: the thread-local block is its last part.
RODATA_END = re.compile(r"([ \t]*_thread_local_end = ABSOLUTE\(\.\);[ \t]*\n)([ \t]*\} > default_rodata_seg[ \t]*\n)")
OWN_SECTION = """\
  /* Its own output section, so that the linker drops the entries of dropped functions (tools/unwind_tables.py). */
  .eh_frame : ALIGN(4)
  {
    __eh_frame = ABSOLUTE(.);
    KEEP(*(.eh_frame))
    LONG(0);
  } > default_rodata_seg
  ASSERT((ADDR(.eh_frame) == ADDR(.flash.rodata) + SIZEOF(.flash.rodata)), "A gap between .flash.rodata and .eh_frame: the image would have two data segments and not start.")
"""


class UnwindError(Exception):
    pass


def rewrite(text: str) -> str:
    """The linker script with .eh_frame in an output section of its own."""
    text, tables = TABLE.subn("", text)
    text, ends = RODATA_END.subn(lambda m: m[1] + "    . = ALIGN(4);\n" + m[2] + OWN_SECTION, text)
    if (tables, ends) != (1, 1):
        raise UnwindError(
            f"{SCRIPT} is not the one this was written for (the table found {tables} times, the end of .flash.rodata "
            f"{ends} times): read the new core's {SCRIPT} and bring tools/unwind_tables.py in line with it"
        )
    return text


def data_segments(image: bytes) -> "list[tuple[int, int]]":
    """(address, length) of every segment of a firmware.bin that the flash cache maps as data."""
    if image[:1] != b"\xe9":
        raise UnwindError("not a firmware image")
    out, at = [], 24
    for _ in range(image[1]):
        addr, size = struct.unpack_from("<II", image, at)
        at += 8 + size
        if 0x3C000000 <= addr < 0x3E000000:
            out.append((addr, size))
    return out


def check(elf: str, image: str) -> str:
    """A line about the finished image's table; raises on an entry without a function, two of one, or a table outside
    the data segment."""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "release_gate"))
    from check_image_size import elf_sections, elf_symbols
    from check_tg_poll_stack import eh_frames, elf_memory

    with open(elf, "rb") as fh:
        blob = fh.read()
    symbols = elf_symbols(blob, elf_sections(blob), {"__eh_frame", "_rodata_reserved_end"})
    start, end = symbols["__eh_frame"][0], symbols["_rodata_reserved_end"][0]
    entries = [pc for pc, _lsda in eh_frames(elf_memory(elf), start)]
    live = [pc for pc in entries if pc]
    dead, double = len(entries) - len(live), len(live) - len(set(live))
    if dead or double or not entries:
        raise UnwindError(f"of {len(entries)} unwind entries {dead} belong to no function, {double} repeat one")
    with open(image, "rb") as fh:
        segments = data_segments(fh.read())
    if len(segments) != 1 or not segments[0][0] < start < end <= sum(segments[0]):
        raise UnwindError(
            f"the unwind table {start:#x} to {end:#x} is not inside the image's one data segment: {segments}"
        )
    return f"one unwind entry for each of {len(entries)} functions, {end - start} B, in the image's data segment"


def install(env) -> None:
    tools = os.path.join(env["PROJECT_DIR"], "tools")
    sys.path.insert(0, tools)
    import engine_filter

    if engine_filter.engine_number(env.GetProjectOption(engine_filter.ENGINE_OPTION, "")) != 2:
        return
    flags = list(env["LINKFLAGS"])
    build = env.subst("$BUILD_DIR")
    found = [os.path.join(env.subst(str(d)), SCRIPT) for d in env["LIBPATH"]]
    found = [p for p in found if os.path.isfile(p) and os.path.dirname(p) != build]
    if flags.count(SCRIPT) != 1 or not found:
        raise UnwindError(f"the link names {SCRIPT} {flags.count(SCRIPT)} times, found in: {found}")
    with open(found[0], encoding="utf-8") as fh:
        text = rewrite(fh.read())
    own = os.path.join(build, "sections_unwind.ld")
    os.makedirs(build, exist_ok=True)
    with open(own, "w", encoding="utf-8") as fh:
        fh.write(text)
    flags[flags.index(SCRIPT)] = own
    env.Replace(LINKFLAGS=flags)
    env.Depends(env["PIOMAINPROG"], env.File(own))

    cmd = f'"$PYTHONEXE" "{os.path.join(tools, "unwind_tables.py")}" "$PROGPATH" "$TARGET"'
    env.AddPostAction(
        os.path.join("$BUILD_DIR", "${PROGNAME}.bin"), env.VerboseAction(cmd, "Checking the unwind table")
    )


def main(argv: "list[str]") -> int:
    try:
        print("unwind_tables: " + check(*argv))
    except (UnwindError, ValueError, KeyError) as exc:
        print(f"unwind_tables: FAIL: {exc}")
        return 1
    return 0


if "Import" in globals():  # run by PlatformIO as an extra script
    Import("env")  # noqa: F821  (platformio construction environment)
    try:
        install(env)  # noqa: F821
    except UnwindError as exc:
        print(f"unwind_tables: FAIL: {exc}")
        env.Exit(1)  # noqa: F821
elif __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
