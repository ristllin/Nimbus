"""check_price_file and gen_price_file (lane E2-PRC2): the committed price file is the table, and a
change to the table that is not regenerated fails, row by row."""

from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check_price_file as C  # noqa: E402

GEN = C._gen()


def test_the_committed_file_is_the_table():
    assert C.problem(GEN.OUT) == ""
    assert C.main([]) == 0


def test_a_table_change_without_regenerating_fails(tmp_path):
    header = tmp_path / "model_price_defaults.h"
    text = GEN.HEADER.read_text()
    assert '{"anthropic", "claude-fable-5-2", 8000000,' in text
    header.write_text(
        text.replace('{"anthropic", "claude-fable-5-2", 8000000,', '{"anthropic", "claude-fable-5-2", 9000000,')
    )
    why = C.problem(GEN.OUT, header)
    assert "claude-fable-5-2" in why and "in=9000000" in why


def test_a_date_change_without_regenerating_fails(tmp_path):
    header = tmp_path / "model_price_defaults.h"
    text = GEN.HEADER.read_text()
    header.write_text(text.replace(f'kBuiltinPricesAsOf = "{GEN.table_date()}"', 'kBuiltinPricesAsOf = "2099-01-01"'))
    assert "date 2099-01-01" in C.problem(GEN.OUT, header)


def test_a_missing_file_fails(tmp_path):
    assert "missing" in C.problem(tmp_path / "prices.txt")


def test_the_generator_writes_every_model_row_and_no_provider_default():
    text = GEN.build()
    lines = text.splitlines()
    assert lines[0] == "nimbus-prices 1" and lines[1] == f"date {GEN.table_date()}"
    rows = GEN.builtin_rows()
    models = [r for r in rows if r[1] != "*"]
    assert len(lines) - 2 == len(models)
    for (slot, fam, f), line in zip(models, lines[2:]):
        assert line.startswith(f"row p={slot} m={fam} in={f['in']} out={f['out']}")
    assert not any(" m=* " in ln for ln in lines)
    assert len(text.encode()) <= GEN.MAX_BYTES


def test_the_generator_refuses_what_the_device_refuses(tmp_path):
    import pytest

    header = tmp_path / "model_price_defaults.h"
    text = GEN.HEADER.read_text()
    header.write_text(text.replace('{"openai", "gpt-6-astra", 10000000,', '{"openai", "gpt-6-astra", 0,'))
    with pytest.raises(SystemExit):
        GEN.build(header)


def test_a_line_ending_or_a_missing_final_newline_fails(tmp_path):
    text = GEN.OUT.read_bytes()
    crlf = tmp_path / "crlf.txt"
    crlf.write_bytes(text.replace(b"\n", b"\r\n"))
    short = tmp_path / "short.txt"
    short.write_bytes(text.rstrip(b"\n"))
    assert C.problem(crlf) and C.problem(short)


def test_a_table_row_the_generator_cannot_read_fails_the_gate(tmp_path):
    import pytest

    header = tmp_path / "model_price_defaults.h"
    text = GEN.HEADER.read_text()
    for old, new in (
        ('{"openai", "gpt-6-astra", 10000000,', '{"openai", "gpt-6-astra", 10000000u,'),
        ('{"openai", "gpt-6-astra", 10000000,', '{"openai", "gpt-6-astra", 5000000 * 2,'),
        # a suffix on a later field: dropping it would shorten the row silently, not stop the generator
        (
            '{"openai", "gpt-5.6", 5000000, 30000000, 0, 500000, 6250000}',
            '{"openai", "gpt-5.6", 5000000, 30000000, 0, 500000u, 6250000}',
        ),
    ):
        assert old in text  # a swap that changes nothing proves nothing
        header.write_text(text.replace(old, new))
        with pytest.raises(SystemExit):
            C.problem(GEN.OUT, header)


def test_the_generators_check_compares_bytes_too(tmp_path):
    crlf = tmp_path / "prices.txt"
    crlf.write_bytes(GEN.OUT.read_bytes().replace(b"\n", b"\r\n"))
    assert GEN.main(["--check", "--out", str(crlf)]) == 1
    assert GEN.main(["--check"]) == 0
