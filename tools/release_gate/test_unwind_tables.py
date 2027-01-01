"""tools/unwind_tables.py: the unwind table as an output section of its own (lane E2-SIZ2), and the check of each image.

Without it the linker kept 21,386 entries for the 9,472 functions of an esp32s3-cyd-e2 image: 337,712 B. The script of the
pinned core is not in this repository, so its two places are quoted here; where the core is installed the real one is read."""

from __future__ import annotations

import glob
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(REPO, "tools"))

import check_engine_filter  # noqa: E402
import unwind_tables as ut  # noqa: E402

CORE = """\
  .flash.rodata : ALIGN(0x10)
  {
    _flash_rodata_start = ABSOLUTE(.);
    *(.gcc_except_table .gcc_except_table.*)

 . = ALIGN(4);
 __eh_frame = ABSOLUTE(.);
    KEEP(*(.eh_frame))
    /**
     * As we are not linking with crtend.o, which includes the CIE terminator
     * (see __FRAME_END__ in libgcc sources), it is manually provided here.
     */
    LONG(0);
    /**
     * C++ constructor tables.
     */
 __init_array_start = ABSOLUTE(.);
 _thread_local_start = ABSOLUTE(.);
    *(.tbss.*)
    _thread_local_end = ABSOLUTE(.);
  } > default_rodata_seg

  _flash_rodata_align = ALIGNOF(.flash.rodata);
  .flash.rodata_noload (NOLOAD) :
"""


def section(text: str, name: str) -> str:
    body = text[text.index(f"  {name} :") :]
    return body[: body.index("} > default_rodata_seg")]


def moved(text: str) -> None:
    rodata, table = section(text, ".flash.rodata"), section(text, ".eh_frame")
    assert "eh_frame" not in rodata
    assert [table.count(x) for x in ("__eh_frame = ABSOLUTE(.);", "KEEP(*(.eh_frame))", "LONG(0);")] == [1, 1, 1]
    # FreeRTOS computes the thread pointer from .flash.rodata: the block stays there, and nothing stands behind it
    assert rodata.rstrip().endswith("_thread_local_end = ABSOLUTE(.);\n    . = ALIGN(4);")
    order = [
        text.index(x)
        for x in ("  .flash.rodata :", "  .eh_frame :", "  ASSERT((ADDR(.eh_frame) ==", "  .flash.rodata_noload")
    ]
    assert order == sorted(order)


def test_the_table_moves_behind_rodata_and_nothing_else_does():
    new = ut.rewrite(CORE)
    moved(new)
    # everything but the table, its comment and its terminator is the core's text, line for line
    kept = new.replace(ut.OWN_SECTION, "").replace("    . = ALIGN(4);\n  } >", "  } >")
    assert kept == ut.TABLE.sub("", CORE)
    assert len(CORE.splitlines()) - len(kept.splitlines()) == 8


def test_the_installed_core_is_the_one_it_was_written_for():
    found = glob.glob(
        os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32-libs/esp32s3/qio_opi/sections.ld")
    )
    if not found:
        pytest.skip("no core here: a device build runs the same rewrite and stops on another script")
    with open(found[0], encoding="utf-8") as fh:
        moved(ut.rewrite(fh.read()))


@pytest.mark.parametrize(
    "other",
    [
        CORE.replace("KEEP(*(.eh_frame))", "KEEP(*(.eh_frame .eh_frame.*))"),
        CORE.replace("    LONG(0);\n", ""),
        CORE.replace("_thread_local_end", "_tls_end"),
        CORE.replace("    _thread_local_end = ABSOLUTE(.);\n", "    _thread_local_end = ABSOLUTE(.);\n    *(.more)\n"),
        CORE + CORE,
        ut.rewrite(CORE),
    ],
    ids=["another rule", "no terminator", "no thread-local block", "something behind it", "twice", "already moved"],
)
def test_another_core_stops_the_build(other):
    with pytest.raises(ut.UnwindError, match="sections.ld is not the one"):
        ut.rewrite(other)


# ---- the check of a finished image: a small ELF with a table of our own ----

RODATA, TABLE = 0x3C420020, 0x3C420120


def table_bytes(functions: "list[int]") -> bytes:
    cie = struct.pack("<II", 12, 0) + b"\x01\x00\x01\x7c\x00\x0c\x01\x00"
    out = cie
    for pc in functions:
        out += struct.pack("<IIII", 12, len(out) + 4, pc, 0x20)
    return out + struct.pack("<I", 0)


def elf(table: bytes) -> bytes:
    names = b"\0__eh_frame\0_rodata_reserved_end\0"
    syms = bytes(16) + b"".join(
        struct.pack("<IIIBBH", names.index(n + b"\0"), v, 0, 0, 0, 1)
        for n, v in ((b"__eh_frame", TABLE), (b"_rodata_reserved_end", TABLE + len(table)))
    )
    at = [52, 52 + len(table), 52 + len(table) + len(syms)]
    end = at[2] + len(names)
    rows = [
        (0,) * 7,
        (0, 1, 2, TABLE, at[0], len(table), 0),
        (0, 2, 0, 0, at[1], len(syms), 3),
        (0, 3, 0, 0, at[2], len(names), 0),
    ]
    head = bytearray(52)
    head[:6] = b"\x7fELF\x01\x01"
    struct.pack_into("<I", head, 0x20, end)
    struct.pack_into("<HH", head, 0x2E, 40, len(rows))
    return bytes(head) + table + syms + names + b"".join(struct.pack("<7I", *r) + bytes(12) for r in rows)


def image(*segments: "tuple[int, int]") -> bytes:
    return bytes([0xE9, len(segments)]) + bytes(22) + b"".join(struct.pack("<II", a, n) + bytes(n) for a, n in segments)


def run(tmp_path, functions, *segments) -> str:
    table = table_bytes(functions)
    (tmp_path / "firmware.elf").write_bytes(elf(table))
    (tmp_path / "firmware.bin").write_bytes(image(*(segments or [(RODATA, 0x100 + len(table)), (0x42000020, 64)])))
    return ut.check(str(tmp_path / "firmware.elf"), str(tmp_path / "firmware.bin"))


def test_one_entry_for_each_function_passes(tmp_path):
    assert run(tmp_path, [0x42000020, 0x42000040]).startswith("one unwind entry for each of 2 functions")


@pytest.mark.parametrize(
    ("functions", "why"),
    [
        ([0x42000020, 0, 0], "2 belong to no function, 0 repeat one"),
        ([0x42000020, 0x42000040, 0x42000020], "0 belong to no function, 1 repeat one"),
        ([], "of 0 unwind entries"),
    ],
)
def test_entries_the_linker_should_have_dropped_fail(tmp_path, functions, why):
    with pytest.raises(ut.UnwindError, match=why):
        run(tmp_path, functions)


@pytest.mark.parametrize(
    "segments",
    [
        [(RODATA, 0x100), (TABLE, 52), (0x42000020, 64)],  # a gap: the bootloader maps the first one only
        [(RODATA, 0x104), (0x42000020, 64)],  # the table is cut
        [(0x42000020, 64)],
    ],
)
def test_a_table_outside_the_one_data_segment_fails(tmp_path, segments):
    with pytest.raises(ut.UnwindError, match="not inside the image's one data segment"):
        run(tmp_path, [0x42000020], *segments)


class PioEnv(dict):
    """What install() asks of PlatformIO's construction environment, after the core's own script has run."""

    def __init__(self, tmp_path, engine: str, flags=("-nostartfiles", "-T", "memory.ld", "-T", "sections.ld")):
        for d in ("build", "core"):
            (tmp_path / d).mkdir()
        (tmp_path / "core" / "sections.ld").write_text(CORE, encoding="utf-8")
        super().__init__(
            PROJECT_DIR=REPO,
            LINKFLAGS=list(flags),
            LIBPATH=["$BUILD_DIR", str(tmp_path / "core")],
            PIOMAINPROG="program",
        )
        self.engine, self.build, self.depends, self.post = engine, str(tmp_path / "build"), [], []

    def GetProjectOption(self, name, default=None):  # noqa: N802 - PlatformIO's names
        return self.engine or default

    def subst(self, text):
        return text.replace("$BUILD_DIR", self.build)

    def Replace(self, **kw):  # noqa: N802
        self.update(kw)

    def File(self, path):  # noqa: N802
        return path

    def Depends(self, target, source):  # noqa: N802
        self.depends.append((target, source))

    def VerboseAction(self, cmd, label):  # noqa: N802
        return cmd

    def AddPostAction(self, target, action):  # noqa: N802
        self.post.append((target, action))


@pytest.mark.parametrize("stale", [False, True], ids=["first build", "a build before"])
def test_an_engine_2_link_takes_the_copy_and_the_image_is_read(tmp_path, stale):
    env = PioEnv(tmp_path, "2")
    if stale:  # a file of that name in the build folder is never the core's
        (tmp_path / "build" / "sections.ld").write_text("old", encoding="utf-8")
    ut.install(env)
    own = os.path.join(env.build, "sections_unwind.ld")
    assert env["LINKFLAGS"] == ["-nostartfiles", "-T", "memory.ld", "-T", own]
    with open(own, encoding="utf-8") as fh:
        assert fh.read() == ut.rewrite(CORE)
    assert env.depends == [("program", own)]  # another script links again
    [(target, action)] = env.post
    assert target.endswith("${PROGNAME}.bin") and "unwind_tables.py" in action and "$PROGPATH" in action


def test_an_engine_1_link_stays_the_cores_own(tmp_path):
    env = PioEnv(tmp_path, "")
    before = dict(env)
    ut.install(env)
    assert dict(env) == before and not env.depends and not env.post and not os.listdir(env.build)


def test_a_link_that_names_no_script_stops_the_build(tmp_path):
    with pytest.raises(ut.UnwindError, match="names sections.ld 0 times"):
        ut.install(PioEnv(tmp_path, "2", flags=("-T", "memory.ld")))


def test_every_device_env_runs_the_script_after_the_core_has_set_its_link():
    ini = check_engine_filter.PioIni(os.path.join(REPO, "platformio.ini"))
    envs = ini.device_envs()
    assert len(envs) > 20
    for env in envs:
        assert "post:tools/unwind_tables.py" in ini.scripts(env), env
