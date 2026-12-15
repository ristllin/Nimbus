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


def test_named_envs_must_be_built_from_head(tmp_path):
    bid = "v5.2.1-1200-gabcdef012"
    envs = ["esp32s3", "esp32s3-cyd", "esp32s3-e2", "test-e2"]
    for env in envs:
        d = tmp_path / ".pio" / "build" / env
        d.mkdir(parents=True)
        for f in ("firmware.bin", "firmware.elf"):
            (d / f).write_bytes(b"\x7fELF" + bid.encode() + b"\x00")
    elfs, problems = c.env_elfs(str(tmp_path), envs, bid)
    assert problems == [] and len(elfs) == len(envs)
    # one env missing, one built from another commit: both named, neither read
    for f in ("firmware.bin", "firmware.elf"):
        (tmp_path / ".pio" / "build" / envs[0] / f).unlink()
    (tmp_path / ".pio" / "build" / envs[-1] / "firmware.elf").write_bytes(b"\x7fELFv5.2.1-1100-g0000000\x00")
    elfs, problems = c.env_elfs(str(tmp_path), envs, bid)
    assert len(elfs) == len(envs) - 2
    assert any(p.startswith(envs[0] + ":") for p in problems) and any(p.startswith(envs[-1] + ":") for p in problems)
    assert c.env_elfs(str(tmp_path), envs, None)[1]  # no build id: never a vacuous pass
    assert c.env_elfs(str(tmp_path), [], bid)[1]  # no env: never a vacuous pass


def test_no_mode_is_an_error():
    import pytest

    with pytest.raises(SystemExit):
        c.main([])


def test_run_gate_reads_exactly_the_images_it_requires():
    import run_gate

    src = pathlib.Path(run_gate.__file__).read_text()
    assert 'check_engine_filter.main(["--require-maps", *REQUIRED_IMAGES])' in src
    assert 'check_tls_block.main(["--envs", ",".join(REQUIRED_IMAGES)])' in src
    assert set(run_gate.REQUIRED_IMAGES) == {"esp32s3", "esp32s3-cyd", *run_gate.E2_REQUIRED}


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


def test_a_second_definition_of_a_known_name_fails(tmp_path):
    ok, msgs = c.check_sources(tree(tmp_path, {"src/agent/x.cpp": "thread_local uint32_t t_cardReads = 0;\n"}))
    assert not ok and any("'t_cardReads' is defined 2 times" in m for m in msgs), msgs


def test_an_extern_declaration_beside_the_definition_passes(tmp_path):
    hdr = {
        "lib/core/include/x.h": "extern thread_local uint32_t t_cardReads;\nextern thread_local TurnRole t_turnRole;\n"
    }
    assert c.check_sources(tree(tmp_path, hdr))[0]


def test_a_declarator_list_needs_every_name_known(tmp_path):
    ok, msgs = c.check_sources(tree(tmp_path / "a", {"src/a.cpp": "static thread_local int t_x = 0, t_pin2;\n"}))
    assert not ok and any("'t_x'" in m for m in msgs) and any("'t_pin2'" in m for m in msgs)
    # a list naming a known one beside an unknown one: the unknown fails, the known one counts as a second definition
    ok, msgs = c.check_sources(tree(tmp_path / "b", {"src/b.cpp": "thread_local int *t_y, t_cardReads;\n"}))
    assert not ok and any("'t_y'" in m for m in msgs) and any("defined 2 times" in m for m in msgs)
    assert [n for _, n, _ in c.declarations("thread_local std::map<int, int> t_m{}, t_n;\n")] == ["t_m", "t_n"]


def test_c11_thread_local_and_every_source_extension_count(tmp_path):
    for ext in (".ino", ".hh", ".cxx", ".tcc", ".c"):
        decl = "_Thread_local int t_c11;\n" if ext == ".c" else "thread_local int t_ext;\n"
        ok, msgs = c.check_sources(tree(tmp_path / ext.strip("."), {"src/f" + ext: decl}))
        assert not ok, ext


# ---- wiring ----
def _workflow(name):
    return (pathlib.Path(c.REPO) / ".github" / "workflows" / name).read_text()


def _uncommented(text):
    return "\n".join(ln for ln in text.splitlines() if not ln.lstrip().startswith("#"))


def _job(text, name):
    m = re.search(rf"^  {re.escape(name)}:\n(.*?)(?=^  [A-Za-z0-9_-]+:\s*$|\Z)", text, re.M | re.S)
    assert m, f"job {name} not found"
    return m.group(1)


def _step(job_text, needle):
    """The one step of the job whose text holds `needle` (comments already stripped)."""
    steps = [st for st in re.split(r"^      - ", job_text, flags=re.M)[1:] if needle in st]
    assert len(steps) == 1, f"{len(steps)} steps hold {needle}"
    return steps[0]


def _not_softened(step):
    assert "|| true" not in step and "continue-on-error" not in step, step


def test_the_build_job_reads_each_elf_it_built():
    job = _job(_uncommented(_workflow("checks.yml")), "engine-images")
    built = re.search(r"run: pio run((?: -e \S+)+)\n", job)
    assert built, "the build step moved"
    envs = re.findall(r"-e (\S+)", built.group(1))
    step = _step(job, "check_tls_block.py")
    _not_softened(step)
    call = re.search(r"run: python3 tools/release_gate/check_tls_block\.py((?: --elf \S+)+)\n", step)
    assert call, step
    assert sorted(re.findall(r"\.pio/build/([^/]+)/firmware\.elf", call.group(1))) == sorted(envs)


def test_the_gate_logic_job_checks_the_sources():
    job = _job(_uncommented(_workflow("checks.yml")), "gate-logic")
    step = _step(job, "check_tls_block.py")
    _not_softened(step)
    assert re.search(r"run: python3 tools/release_gate/check_tls_block\.py --sources\s*$", step, re.M)


def test_the_softened_or_commented_forms_fail_the_pins():
    import pytest

    text = _workflow("checks.yml")
    line = "run: python3 tools/release_gate/check_tls_block.py --sources"
    for bad in (text.replace(line, line + " || true"), text.replace("        " + line, "        # " + line)):
        with pytest.raises(AssertionError):
            job = _job(_uncommented(bad), "gate-logic")
            step = _step(job, "check_tls_block.py")
            _not_softened(step)
            assert re.search(r"run: python3 tools/release_gate/check_tls_block\.py --sources\s*$", step, re.M)


def _release_gate_calls(text, tmp_path):
    """The release job's gate step executed with every tool stubbed (test_release_gate's harness): the envs the
    thread-local check read, in order, and the envs REL_GATES names."""
    import test_release_gate as trg

    sys.path.insert(0, str(pathlib.Path(c.REPO) / "tools" / "release"))
    import publish_candidate as pc

    plan = pc.make_plan(pc.load_table(), "v5.2.0", pc.SOURCE_REPO)
    cmds = trg._executed_commands(text, plan.env_text(), tmp_path)
    read = re.findall(r"check_tls_block\.py --elf \.pio/build/([^/]+)/firmware\.elf", "\n".join(cmds["gate"]))
    env = dict(ln.split("=", 1) for ln in plan.env_text().splitlines() if ln.startswith("REL_GATES="))
    gated = [g.split(":")[1] for g in env["REL_GATES"].split()]
    return read, gated


def test_the_release_loop_reads_every_gated_elf_once(tmp_path):
    text = _workflow("release.yml")
    assert "check_tls_block.py" in _uncommented(_job(text, "release"))
    read, gated = _release_gate_calls(text, tmp_path)
    assert gated and read == gated
    for line in _job(_uncommented(text), "release").splitlines():
        if "check_tls_block.py" in line:
            assert "|| true" not in line, line


def test_the_release_pin_catches_a_skipped_variant(tmp_path):
    text = _workflow("release.yml")
    old = '            python3 tools/release_gate/check_tls_block.py --elf ".pio/build/$env/firmware.elf"\n'
    assert text.count(old) == 1
    skipped = text.replace(old, '            [ "$v" = freenove-35 ] || ' + old.lstrip())
    read, gated = _release_gate_calls(skipped, tmp_path)
    assert read != gated


def test_build_all_reads_every_row_it_built():
    text = (pathlib.Path(c.REPO) / "tools" / "build_all.sh").read_text()
    loop = re.search(r'^for row in "\$\{MATRIX\[@\]\}"; do\n(?P<body>.*?)^done', _uncommented(text), re.M | re.S)
    assert loop, "the matrix loop moved"
    assert re.search(
        r'if \[ \$rc -eq 0 \] && \[ "\$env" != native \]; then\n\s*gate "tls block \$label" python3 '
        r'tools/release_gate/check_tls_block\.py --elf "\.pio/build/\$env/firmware\.elf"',
        loop.group("body"),
    ), "build_all.sh does not read each built row's thread-local block"
