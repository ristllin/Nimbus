"""Host tests for check_tls_block.py: made-up nm symbol tables, no toolchain needed."""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import check_tls_block as c  # noqa: E402


def table(start: int, end: int) -> str:
    return (
        f"3c600000 D some_global\n{end:08x} A _thread_local_end\n{start:08x} A _thread_local_start\n"
        "423e3064 T pthread_include_pthread_local_storage_impl\n"
    )


def test_baseline_block_passes():
    ok, msg = c.judge("test-e2", table(0x3C6007D0, 0x3C6007E0))
    assert ok and "16 B (0x10)" in msg


def test_smaller_block_passes():
    assert c.judge("x", table(0x3C6007D0, 0x3C6007D0))[0]


def test_one_more_thread_local_fails():
    # The 15 Dec 2026 crash loop: 0x10 -> 0x14.
    ok, msg = c.judge("test-e2", table(0x3C6007D0, 0x3C6007E4))
    assert not ok and "20 B (0x14)" in msg and "over the baseline" in msg


def test_missing_symbols_fail():
    assert not c.judge("x", "3c600000 D some_global\n")[0]
    assert not c.judge("x", "3c6007e0 A _thread_local_end\n")[0]
    assert not c.judge("x", "")[0]


def test_reversed_symbols_fail():
    assert not c.judge("x", table(0x3C6007E0, 0x3C6007D0))[0]


def test_prefixed_names_are_not_read():
    text = "3c6009e0 A _thread_local_end_x\n" + table(0x3C6007D0, 0x3C6007E0)
    assert c.tls_size(text) == 16


def test_no_image_fails(tmp_path, monkeypatch):
    monkeypatch.setattr(c, "built_elfs", lambda repo=c.REPO: [])
    assert c.main([]) == 1


def test_native_is_not_a_device_image(tmp_path):
    for env in ("native", "test-e2"):
        d = tmp_path / ".pio" / "build" / env
        d.mkdir(parents=True)
        (d / "firmware.elf").write_bytes(b"")
    got = [os.path.basename(os.path.dirname(p)) for p in c.built_elfs(str(tmp_path))]
    assert got == ["test-e2"]


def test_missing_elf_fails(monkeypatch):
    monkeypatch.setattr(c, "find_nm", lambda: "/bin/true")
    assert c.main(["--elf", "/nonexistent/firmware.elf"]) == 1
