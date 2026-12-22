"""The rules of a TLS dial that goes on from the last session (lane E2-TLS1), on mbedTLS's own sources.

test/test_tls_resume runs the same cases in the native suite against a stand-in of the library; this run says the
stand-in tells the truth. It needs the C sources of the version the core ships, which PlatformIO keeps in
packages/framework-espidf: present on the release machine, absent on GitHub's gate-logic job, where it says so.
"""

from __future__ import annotations

import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
NO_SOURCES = 77


def test_the_rules_hold_on_the_library_itself(tmp_path):
    run = subprocess.run(
        ["bash", str(ROOT / "tools/tls_resume_lab/run.sh"), str(tmp_path)], capture_output=True, text=True, timeout=600
    )
    if run.returncode == NO_SOURCES:
        pytest.skip(run.stdout.strip())
    assert run.returncode == 0, run.stdout[-3000:] + run.stderr[-3000:]
    assert "TLS RESUME LAB GREEN" in run.stdout and "FAIL" not in run.stdout
