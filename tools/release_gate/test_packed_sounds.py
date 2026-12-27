"""Lane E2-SFX1: src/sfx/sfx_basic_data.h is what tools/sounds/embed_basic.py writes.

The built-in sounds lie there as packed bytes nobody can read in a review. test/test_sfx_clip runs the firmware's own
unpacking over them and pins their samples; this file holds the packer to the same rule and to one form of the header.
"""

from __future__ import annotations

import random
import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "sounds"))
import embed_basic  # noqa: E402
import gz_embed  # noqa: E402
import palette  # noqa: E402

HEADER = ROOT / "src/sfx/sfx_basic_data.h"


def committed() -> str:
    return HEADER.read_text(encoding="utf-8")


def test_the_header_is_the_tools_own_and_holds_every_basic_sound():
    text = committed()
    had = embed_basic.clips_in_header(text)
    assert sorted(had) == sorted(palette.BASIC_EVENTS)
    assert embed_basic.render({s: (rate, pcm) for s, (rate, pcm, _b) in had.items()}, had) == text  # no edit by hand
    for slug, _ident, n, rate in embed_basic._ROW.findall(text):
        assert (int(n), int(rate)) == (len(had[slug][1]), had[slug][0])


def test_a_run_changes_nothing_when_the_samples_are_the_same(tmp_path, monkeypatch, capsys):
    """Without dist/ the samples come from the header itself, with it from the WAVs: the same bytes either way, and
    a header that is not there is an error, never an empty set of sounds."""
    out = tmp_path / "sfx_basic_data.h"
    out.write_text(committed(), encoding="utf-8")
    monkeypatch.setattr(embed_basic, "OUT", out)
    monkeypatch.setattr(embed_basic, "BASIC", tmp_path / "basic")
    assert embed_basic.main() == 0
    assert out.read_text(encoding="utf-8") == committed()
    from gen_tones import write_wav

    (tmp_path / "basic").mkdir()
    for slug, (rate, pcm, _blob) in embed_basic.clips_in_header(committed()).items():
        write_wav(tmp_path / "basic" / f"{slug}.wav", pcm, rate)
    assert embed_basic.main() == 0
    assert out.read_text(encoding="utf-8") == committed()
    monkeypatch.setattr(embed_basic, "BASIC", tmp_path / "nothing")
    out.unlink()
    assert embed_basic.main() == 1 and not out.exists()
    assert "run build_assets.py first" in capsys.readouterr().out


@pytest.mark.parametrize("n", (1, 2, 3, 1000))
def test_any_samples_come_back(n):
    rng = random.Random(n)
    for pcm in (
        [rng.choice((-32768, 32767, 0, rng.randint(-32768, 32767))) for _ in range(n)],
        [0] * n,
        [-32768] * n,
        [(i * 37) % 65536 - 32768 for i in range(n)],
    ):
        assert embed_basic.unpack_clip(embed_basic.pack_clip(pcm)) == pcm
        for order in range(embed_basic.MAX_ORDER + 1):
            assert embed_basic.unpack_clip(gz_embed.pack(embed_basic.body_of(pcm, order))) == pcm


def test_the_packer_stays_inside_what_the_firmware_unpacks():
    limit = re.search(r"kClipMaxOrder = (\d+);", (ROOT / "lib/core/include/nimbus/sfx_clip.h").read_text())
    assert int(limit.group(1)) == embed_basic.MAX_ORDER
