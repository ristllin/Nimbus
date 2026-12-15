"""Host tests for check_tls_block.py: made-up nm symbol tables and source trees, the real tree's sources, and the
workflow wiring (the build and release jobs read every ELF they just built; the gate-logic job checks the sources)."""

from __future__ import annotations

import os
import pathlib
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import check_tls_block as c  # noqa: E402

KNOWN_DECLS = {
    "lib/core/src/orch_connector_grant.cpp": "thread_local ConnectorGrant t_grant = ConnectorGrant::Owner;\n",
    "lib/core/src/orch_episodic_log.cpp": "thread_local uint32_t t_cardReads = 0;   // card reads\n",
    "lib/core/src/orch_model_defaults.cpp": "thread_local TurnRole t_turnRole = TurnRole::Owner;\n",
    "lib/harness/src/providers/model_override.cpp": "thread_local const ScopedModelOverride* t_pin = nullptr;\n",
}


def table(start: int, end: int) -> str:
    return (
        f"3c600000 D some_global\n{end:08x} A _thread_local_end\n{start:08x} A _thread_local_start\n"
        "423e3064 T pthread_include_pthread_local_storage_impl\n"
    )


def tree(tmp_path, extra=None):
    files = dict(KNOWN_DECLS)
    files.update(extra or {})
    for rel, text in files.items():
        p = tmp_path / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    return str(tmp_path)


# ---- images ----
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


def test_missing_elf_fails(monkeypatch):
    monkeypatch.setattr(c, "find_nm", lambda: "/bin/true")
    assert c.main(["--elf", "/nonexistent/firmware.elf"]) == 1


def test_default_run_needs_every_product_env_built_from_head(tmp_path):
    bid = "v5.2.1-1200-gabcdef012"
    for env in c.check_image_size.PRODUCT_ENVS:
        d = tmp_path / ".pio" / "build" / env
        d.mkdir(parents=True)
        for f in ("firmware.bin", "firmware.elf"):
            (d / f).write_bytes(b"\x7fELF" + bid.encode() + b"\x00")
    elfs, problems = c.product_elfs(str(tmp_path), bid)
    assert problems == [] and len(elfs) == len(c.check_image_size.PRODUCT_ENVS)
    # one env missing, one built from another commit: both named, neither read
    gone, old = c.check_image_size.PRODUCT_ENVS[0], c.check_image_size.PRODUCT_ENVS[-1]
    for f in ("firmware.bin", "firmware.elf"):
        (tmp_path / ".pio" / "build" / gone / f).unlink()
    (tmp_path / ".pio" / "build" / old / "firmware.elf").write_bytes(b"\x7fELFv5.2.1-1100-g0000000\x00")
    elfs, problems = c.product_elfs(str(tmp_path), bid)
    assert len(elfs) == len(c.check_image_size.PRODUCT_ENVS) - 2
    assert any(p.startswith(gone + ":") for p in problems) and any(p.startswith(old + ":") for p in problems)
    assert c.product_elfs(str(tmp_path), None)[1]  # no build id: never a vacuous pass


# ---- sources ----
def test_the_tree_passes():
    ok, msgs = c.check_sources()
    assert ok, msgs


def test_the_known_four_pass(tmp_path):
    assert c.check_sources(tree(tmp_path))[0]


def test_a_new_thread_local_fails_with_why(tmp_path):
    for decl in (
        "thread_local uint32_t t_refused = 0;\n",
        "static thread_local bool s_flag;\n",
        "__thread int counter;\n",
        "namespace {\nthread_local std::vector<int> v{1, 2};\n}\n",
        "thread_local\nconst char* p = nullptr;\n",
    ):
        ok, msgs = c.check_sources(tree(tmp_path / str(abs(hash(decl))), {"src/new.cpp": decl}))
        assert not ok, decl
        assert any("not one of the known four" in m and "every task's stack" in m for m in msgs), msgs


def test_a_header_counts_and_comments_and_strings_do_not(tmp_path):
    assert not c.check_sources(tree(tmp_path / "h", {"include/x.h": "thread_local int t_x;\n"}))[0]
    quiet = '// a thread_local here\n/* __thread there */\nconst char* s = "thread_local int q;";\n'
    assert c.check_sources(tree(tmp_path / "q", {"lib/core/src/y.cpp": quiet}))[0]


def test_a_known_one_gone_fails(tmp_path):
    root = tree(tmp_path)
    (tmp_path / "lib/core/src/orch_episodic_log.cpp").write_text("uint32_t g_cardReads = 0;\n")
    ok, msgs = c.check_sources(root)
    assert not ok and any("t_cardReads" in m for m in msgs)


# ---- wiring ----
def _workflow(name):
    return (pathlib.Path(c.REPO) / ".github" / "workflows" / name).read_text()


def test_the_release_loop_reads_every_gated_elf():
    loop = re.search(
        r'read -r -a gates <<< "\$REL_GATES"\n\s*for g in "\$\{gates\[@\]\}"; do\n(?P<body>.*?)\n\s*done',
        _workflow("release.yml"),
        re.S,
    )
    assert loop, "the release gate loop moved"
    assert re.search(r'check_tls_block\.py\s+--elf "\.pio/build/\$env/firmware\.elf"', loop.group("body"))


def test_the_build_job_reads_each_elf_it_built_and_gate_logic_checks_the_sources():
    text = _workflow("checks.yml")
    built = re.search(r"run: pio run((?: -e \S+)+)\n", text)
    assert built, "the build step moved"
    envs = re.findall(r"-e (\S+)", built.group(1))
    call = re.search(r"run: python3 tools/release_gate/check_tls_block\.py((?: --elf \S+)+)\n", text)
    assert call, "checks.yml does not read the built ELFs' thread-local block"
    assert sorted(re.findall(r"\.pio/build/([^/]+)/firmware\.elf", call.group(1))) == sorted(envs)
    gate_logic = text[text.index("  gate-logic:") :]
    assert "python3 tools/release_gate/check_tls_block.py --sources" in gate_logic
