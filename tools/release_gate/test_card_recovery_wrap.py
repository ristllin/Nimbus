"""Host tests of check_card_recovery_wrap.py (lane E2-Z57): the ELF readers on recorded tool output."""

import check_card_recovery_wrap as w

NM = """42006bc8 T _Z11sdcard_inithP8SPIClassi
42005dd8 T _ZN2fs4SDFS5beginEhR8SPIClassmPKchb
422edbac T __wrap__Z11sdcard_inithP8SPIClassi
"""

DIS_WRAPPED = """42005e0b:\te98081        \tl32r\ta8, 4200040c <_stext+0x3ec> (422edbac <__wrap__Z11sdcard_inithP8SPIClassi>)
42005e0e:\t0008e0        \tcallx8\ta8
"""
DIS_PLAIN = """42005e0b:\te98081        \tl32r\ta8, 4200040c <_stext+0x3ec> (42006bc8 <_Z11sdcard_inithP8SPIClassi>)
42005e0e:\t0008e0        \tcallx8\ta8
"""


def test_symbols_are_read_from_nm():
    s = w.symbols(NM)
    assert s[w.REAL] == 0x42006BC8 and s[w.WRAP] == 0x422EDBAC and s[w.BEGIN] == 0x42005DD8


def test_sd_begin_calling_the_wrap_passes_and_the_bare_call_fails():
    wrap = w.symbols(NM)[w.WRAP]
    assert w.begin_calls(DIS_WRAPPED, wrap)
    assert not w.begin_calls(DIS_PLAIN, wrap)  # a framework that skips the wrapped init: the gate fails


def test_a_missing_image_fails(tmp_path):
    errs = w.check(str(tmp_path / "firmware.elf"))
    assert errs and "not built" in errs[0]
    assert w.main(["--elf", str(tmp_path / "firmware.elf")]) == 1
