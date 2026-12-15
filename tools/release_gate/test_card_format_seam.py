"""Lane R522: the Format card's test seam (FAULT sd mbr, CARDMBRSTART; src/sys/card_format_seam.cpp) stays out of
every image the release publishes. The seam wraps FatFs's write entry point (-Wl,--wrap=ff_disk_write) and is
compiled only with NIMBUS_CARD_FORMAT_SEAM; platformio.ini gives both to the test and test-cyd envs only (and to
testuart, which extends test). A product
env that ever gets the flag (directly, through ${s3.format_seam_flags}, or by extending a test env) fails here."""

from __future__ import annotations

import os
import pathlib
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import check_image_size as cis  # noqa: E402  (parse_ini, merged_options: the image gate's reading of the ini)

REPO = pathlib.Path(__file__).resolve().parents[2]
SEAM_ENVS = {"test", "test-cyd", "testuart"}   # testuart extends test (the same console over UART)
SEAM_MARKS = ("format_seam_flags", "NIMBUS_CARD_FORMAT_SEAM", "--wrap=ff_disk_write")


def _expand(cp, text: str, depth: int = 0) -> str:
    """${section.option} references expanded (PlatformIO's interpolation), so an indirect flag is seen too."""
    if depth > 8:
        return text

    def one(m):
        sec, opt = m.group(1), m.group(2)
        return _expand(cp, cp[sec].get(opt, ""), depth + 1) if cp.has_section(sec) else m.group(0)

    return re.sub(r"\$\{([^}.]+)\.([^}]+)\}", one, text)


def _flags(cp, env: str) -> str:
    return _expand(cp, cis.merged_options(cp, f"env:{env}").get("build_flags", ""))


def _release_envs() -> "list[str]":
    text = (REPO / ".github" / "workflows" / "release.yml").read_text()
    m = re.search(r"pio run((?: -e \S+)+)\n", text)
    assert m, "release.yml's build step moved"
    return re.findall(r"-e (\S+)", m.group(1))


def _seam_envs(cp) -> "set[str]":
    return {e for e in cis.env_names(cp) if any(k in _flags(cp, e) for k in SEAM_MARKS)}


def test_the_seam_reaches_only_the_test_console_images():
    cp = cis.parse_ini(str(REPO / "platformio.ini"))
    assert _seam_envs(cp) == SEAM_ENVS
    for env in SEAM_ENVS:
        f = _flags(cp, env)
        assert "-DNIMBUS_TEST" in f and "-DNIMBUS_CARD_FORMAT_SEAM=1" in f and "-Wl,--wrap=ff_disk_write" in f, env


def test_no_published_image_carries_the_seam():
    cp = cis.parse_ini(str(REPO / "platformio.ini"))
    published = _release_envs()
    assert set(published) >= {"esp32s3", "esp32s3-cyd", "esp32s3-cyd-35", "esp32s3-cyd-40"}
    for env in published:
        assert not any(k in _flags(cp, env) for k in SEAM_MARKS), f"{env} links the Format card's test seam"


def test_a_product_env_given_the_flag_fails(tmp_path):
    text = (REPO / "platformio.ini").read_text()
    bad = text.replace(
        'build_flags = ${s3.build_flags} ${s3.sd_wrap_flags} -DNIMBUS_OTA_VARIANT=\\"esp32s3\\"',
        'build_flags = ${s3.build_flags} ${s3.sd_wrap_flags} ${s3.format_seam_flags} -DNIMBUS_OTA_VARIANT=\\"esp32s3\\"',
    )
    assert bad != text, "the esp32s3 env's build_flags line moved"
    p = tmp_path / "platformio.ini"
    p.write_text(bad)
    cp = cis.parse_ini(str(p))
    assert "esp32s3" in _seam_envs(cp)


def test_the_seam_source_compiles_to_nothing_without_the_test_define():
    src = (REPO / "src" / "sys" / "card_format_seam.cpp").read_text()
    body = src.split('#include "card_format_seam.h"', 1)[1]
    assert body.lstrip().startswith("\n#if defined(NIMBUS_TEST)") or body.lstrip().startswith("#if defined(NIMBUS_TEST)")
    assert body.rstrip().endswith("#endif  // NIMBUS_TEST")
    wrap = src.index("extern \"C\" DRESULT __wrap_ff_disk_write")
    assert src.rfind("#if defined(NIMBUS_CARD_FORMAT_SEAM)", 0, wrap) > src.rfind("#endif", 0, wrap)
