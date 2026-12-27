"""The web page's engine-2 setting rows, drawn by the page's own _e2Row (lane E2-CCH1).

The device (src/net/webui.cpp) and the hosted daemon (nimbusd web_api.h) send the same rows
(lib/core/include/nimbus/orch/e2_settings_rows.h): [field, label, min, max, value] draws a number input; a
row of two choices adds the labels of its min and max and its hint and draws a choice list. The rows are
the golden test/golden/e2_setting_rows.json, which test_e2_z8_wiring writes from the C++ helper itself. Here
_e2Row is cut out of include/web/ui_js.h and run under node on each of them, and on a five-element row as
every reader knew it before the choice rows (an old row still draws a number input, never a list).
"""

from __future__ import annotations

import json
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
UI_JS = ROOT / "include" / "web" / "ui_js.h"
ROWS = ROOT / "test" / "golden" / "e2_setting_rows.json"


def _function(src: str, name: str) -> str:
    start = src.index(f"function {name}(")
    depth = 0
    for i in range(src.index("{", start), len(src)):
        depth += {"{": 1, "}": -1}.get(src[i], 0)
        if depth == 0:
            return src[start : i + 1]
    raise AssertionError(f"{name}: no end")


def _draw(rows: list) -> list[str]:
    node = shutil.which("node")
    if not node:
        pytest.skip("node is not installed")
    src = UI_JS.read_text(encoding="utf-8")
    code = "\n".join(_function(src, f) for f in ("_opt", "_e2Row")) + (
        "\nconst rows = JSON.parse(require('fs').readFileSync(0, 'utf8'));"
        "\nprocess.stdout.write(JSON.stringify(rows.map(_e2Row)));"
    )
    out = subprocess.run(
        [node, "-e", code], input=json.dumps(rows), capture_output=True, text=True, timeout=60, check=True
    )
    return json.loads(out.stdout)


def _golden_sets() -> list[list]:
    return [json.loads(line) for line in ROWS.read_text(encoding="utf-8").splitlines() if line.strip()]


def test_every_golden_row_draws_its_own_control():
    for rows in _golden_sets():
        html = _draw(rows)
        assert len(html) == len(rows) == 6  # E2-PHO1: the photo budget is the sixth (a number row)
        for row, h in zip(rows, html):
            assert f"id={row[0]} data-e2=1" in h
            if len(row) > 5:
                assert h.startswith(f"<label for={row[0]}>{row[1]} <span class=hint>{row[6]}</span></label><select ")
                assert re.findall(r"<option value=\"(\d+)\"[^>]*>([^<]*)", h) == [
                    (str(row[2]), row[5][0]),
                    (str(row[3]), row[5][1]),
                ]
                assert "type=number" not in h
            else:
                assert f"type=number min={row[2]} max={row[3]}" in h
                assert "<select" not in h


def test_the_cache_lifetime_row_offers_five_minutes_and_an_hour():
    for rows in _golden_sets():
        cache = [r for r in rows if r[0] == "e2_cache_min"]
        assert len(cache) == 1
        assert cache[0][2:4] == [5, 60] and len(cache[0][5]) == 2  # the labels of 5 and of 60
        assert cache[0][4] in (5, 60)
        assert chr(0x2014) not in json.dumps(cache[0], ensure_ascii=False)  # no em dash in copy


def test_the_photo_budget_row_is_a_number_from_two_to_six():
    for rows in _golden_sets():
        (photos,) = [r for r in rows if r[0] == "e2_photos_in_view"]
        assert photos[1:5] == ["Earlier photos sent as images (Mistral, Cumulo)", 2, 6, 6] and len(photos) == 5
        (h,) = _draw([photos])
        assert "type=number min=2 max=6" in h


def test_an_old_five_element_row_still_draws_a_number():
    (h,) = _draw([["e2_max_rounds", "Max rounds per turn", 8, 64, 40]])
    assert h == (
        "<label for=e2_max_rounds>Max rounds per turn <span class=hint>(8&ndash;64)</span></label>"
        "<input id=e2_max_rounds data-e2=1 type=number min=8 max=64>"
    )
