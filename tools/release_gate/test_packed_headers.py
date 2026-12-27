"""Lane E2-SIZE1: the packed headers are their sources, and an edit by hand is caught.

include/web/page_gz.h (tools/gen_web_page.py) and nimbus/docs_pack*_gz.h (tools/gen_docs_pack.py) hold the web page
and the docs as gzip bytes nobody can read in a review, so their `--check` is the only thing between a stale or
edited header and an image. Each case changes one thing in a copy of the tree and runs the real check on it.
"""

from __future__ import annotations

import hashlib
import os
import re
import shutil
import subprocess
import sys
import zlib
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_engine_filter  # noqa: E402
import check_no_harness_lines as harness_lines  # noqa: E402
import gz_embed  # noqa: E402
import pio_fresh_check  # noqa: E402

PAGE = "include/web/page_gz.h"
DOCS = ("lib/core/include/nimbus/docs_pack_gz.h", "lib/core/include/nimbus/docs_pack_e2_gz.h")
GENERATOR = {PAGE: "tools/gen_web_page.py", **{d: "tools/gen_docs_pack.py" for d in DOCS}}
HEADERS = tuple(GENERATOR)


@pytest.fixture
def tree(tmp_path):
    """The generators, their inputs and their outputs."""
    for d in ("include/web", "docs"):
        shutil.copytree(ROOT / d, tmp_path / d)
    files = ["include/web_pages.h", "lib/core/include/nimbus/net/page_split.h", *(f"tools/{t}.py" for t in (
        "gen_web_page", "gen_docs_pack", "gz_embed", "webui_concat_check", "check_no_native_dialogs"))]  # fmt: skip
    files += [f"lib/core/include/nimbus/docs_pack{e}.h" for e in ("_gz", "_e2_gz", "_data", "_e2_data")]
    for f in files:
        (tmp_path / f).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(ROOT / f, tmp_path / f)
    return tmp_path


def run(tree: Path, generator: str, *args: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, generator, *args], cwd=tree, capture_output=True, text=True, timeout=120)


def check(tree: Path, header: str) -> subprocess.CompletedProcess:
    return run(tree, GENERATOR[header], "--check")


def edit(path: Path, change) -> None:
    old = path.read_text(encoding="utf-8")
    new = change(old)
    assert new != old
    path.write_text(new, encoding="utf-8")


def test_the_committed_headers_are_fresh():
    for generator in set(GENERATOR.values()):
        r = run(ROOT, generator, "--check")
        assert r.returncode == 0, r.stdout + r.stderr


@pytest.mark.parametrize("header", HEADERS)
def test_the_same_sources_give_the_same_bytes_and_no_time_stamp(tree, header):
    (tree / header).unlink()
    outs = []
    for _ in range(2):
        assert run(tree, GENERATOR[header]).returncode == 0
        outs.append((tree / header).read_bytes())
        (tree / header).unlink()
    assert outs[0] == outs[1]
    for _name, blob in gz_embed.arrays(outs[0].decode()):
        for member in gz_embed.split(blob):
            assert member[4:8] == b"\0\0\0\0" and member[3] == 0  # no time stamp, no file name


def nudge_byte(text: str, array: int) -> str:
    """One value in the middle of the array-th byte array, changed as a hand edit would."""
    m = [m for m in re.finditer(r"= \{\n((?:[0-9]+,)+\n)+\};", text)][array]
    at = text.index("\n", (m.start() + m.end()) // 2) + 1
    end = text.index(",", at)
    return text[:at] + str((int(text[at:end]) + 1) % 256) + text[end:]


BY_HAND = {
    "a byte of the first array": lambda t: nudge_byte(t, 0),
    "a byte of the last array": lambda t: nudge_byte(t, -1),
    "a row dropped": lambda t: re.sub(r"\n(?:[0-9]+,){32}\n", "\n", t, count=1),
    "a figure in a comment": lambda t: re.sub(r"(\d+) B", lambda m: f"{int(m.group(1)) + 1} B", t, count=1),
    "a line added": lambda t: t + "// tuned\n",
    "the rows joined": lambda t: re.sub(r"(\n(?:[0-9]+,){32})\n", r"\1", t, count=1),
    "a value that is no byte": lambda t: re.sub(r"\n[0-9]+,", "\n300,", t, count=1),
}


@pytest.mark.parametrize("header", HEADERS)
@pytest.mark.parametrize("how", BY_HAND)
def test_a_header_edited_by_hand_fails(tree, header, how):
    assert check(tree, header).returncode == 0
    edit(tree / header, BY_HAND[how])
    r = check(tree, header)
    assert r.returncode == 1 and "stale or was edited by hand" in r.stderr, r.stdout + r.stderr


def test_every_byte_array_of_the_page_is_checked(tree):
    arrays = len(gz_embed.arrays((tree / PAGE).read_text(encoding="utf-8")))
    assert arrays == 5  # both engines' HTML and script, and the logo
    good = (tree / PAGE).read_text(encoding="utf-8")
    for i in range(arrays):
        (tree / PAGE).write_text(nudge_byte(good, i), encoding="utf-8")
        assert check(tree, PAGE).returncode == 1, i


def test_a_changed_docs_table_row_fails(tree):
    edit(
        tree / DOCS[1],
        lambda t: re.sub(
            r"(&kDocsBlocks\[\d+\], \d+, )(\d+)\}", lambda m: f"{m.group(1)}{int(m.group(2)) - 1}}}", t, count=1
        ),
    )
    assert check(tree, DOCS[1]).returncode == 1


@pytest.mark.parametrize(
    "fragment", sorted(p.name for p in (ROOT / "include/web").glob("ui_*.h") if p.name != "ui_wifi.h")
)
def test_a_fragment_edited_without_the_generator_fails(tree, fragment):
    path = tree / "include" / "web" / fragment
    if fragment == "ui_logo.h":
        edit(path, lambda t: t.replace("Nimbus\\\"", "Nimbus!\\\"", 1))
    else:
        edit(
            path,
            lambda t: (
                t.replace(')====="', ' )====="', 1) if fragment != "ui_js.h" else t.replace("const $=", "const  $=", 1)
            ),
        )
    assert check(tree, PAGE).returncode == 1
    assert run(tree, "tools/gen_web_page.py").returncode == 0
    assert check(tree, PAGE).returncode == 0


def test_the_page_asks_for_its_script_by_the_hash_of_the_packed_bytes(tree):
    """A browser keeps a script asked for by its version (page_split.h), so another script needs another version."""

    def versions() -> "list[str]":
        text = (tree / PAGE).read_text(encoding="utf-8")
        blobs = [b for _n, b in gz_embed.arrays(text)]
        named = re.findall(r'kScriptV\[\] = "(\w+)";', text)
        assert named == [hashlib.sha256(b).hexdigest()[:12] for b in (blobs[1], blobs[3])]
        for html, v in zip((blobs[0], blobs[2]), named):
            assert f'<script src="app.js?v={v}"'.encode() in gz_embed.unpack(html)
        return named

    was = versions()
    edit(tree / "include/web/ui_js.h", lambda t: t.replace("const $=", "const  $=", 1))
    assert run(tree, "tools/gen_web_page.py").returncode == 0
    assert not set(was) & set(versions())


def test_a_docs_page_edited_without_the_generator_fails(tree):
    edit(tree / "docs/led-ux.md", lambda t: t.replace(" the ", " that ", 1))
    for header in DOCS:
        assert check(tree, header).returncode == 1


def test_a_comment_between_the_literals_is_not_page_text(tree):
    edit(
        tree / "include/web/ui_js.h",
        lambda t: t.replace("\n// A refresh never shows", "\n// NOTE\n// A refresh never shows", 1),
    )
    assert check(tree, PAGE).returncode == 0


def test_a_new_kind_of_variant_in_a_fragment_is_refused(tree):
    edit(tree / "include/web/ui_memory.h", lambda t: t.replace("NIMBUS_ENGINE == 2", "NIMBUS_ENGINE == 3", 1))
    r = check(tree, PAGE)
    assert r.returncode == 1 and "a fragment may only use" in r.stderr


def test_another_machines_packer_is_no_stale_header(tree):
    """zlib builds differ in the bytes they choose. The same text packed differently is fresh, and is kept."""
    text = (tree / PAGE).read_text(encoding="utf-8")
    old = gz_embed.arrays(text)[-1][1]
    data = gz_embed.unpack(old)
    c = zlib.compressobj(1, zlib.DEFLATED, -15)
    other = gz_embed.HEAD + c.compress(data) + c.flush() + old[-8:]
    assert other != old and gz_embed.unpack(other) == data
    swapped = text.replace(gz_embed.c_array("kLogo", old), gz_embed.c_array("kLogo", other))
    swapped = swapped.replace(f"{len(data)} B, {len(old)} B packed", f"{len(data)} B, {len(other)} B packed")
    (tree / PAGE).write_text(swapped, encoding="utf-8")
    assert check(tree, PAGE).returncode == 0
    assert run(tree, "tools/gen_web_page.py").returncode == 0
    assert (tree / PAGE).read_text(encoding="utf-8") == swapped


def image_of(tree: Path, *headers: str) -> bytes:
    """A stand-in image: the headers' byte arrays between other bytes, as the linker lays them."""
    arrays = [b for h in headers for _n, b in gz_embed.arrays((tree / h).read_text(encoding="utf-8"))]
    return b"\xe9\x07" + b"\xff\0padding\0".join(arrays) + b"\0tail"


@pytest.mark.parametrize("line", ["(Correction: that has not been saved.)", "(Note: this was not checked live.)"])
@pytest.mark.parametrize("where", ["the page", "the script", "a docs page"])
def test_a_forbidden_line_inside_a_packed_body_is_still_found(tree, line, where):
    """Ruling 6 of the lane: check_no_harness_lines.py reads images, and an image now holds this text packed."""
    assert harness_lines.problems({"cyd": image_of(tree, *HEADERS)}) == []
    if where == "a docs page":
        edit(tree / "docs/led-ux.md", lambda t: t.rstrip("\n") + f"\n\n{line}\n")
    elif where == "the page":
        edit(tree / "include/web/ui_loops.h", lambda t: t.replace(')====="', f'<p>{line}</p>)====="', 1))
    else:
        edit(tree / "include/web/ui_js.h", lambda t: t.replace("const $=", f"const note='{line}';const $=", 1))
    header = DOCS[1] if where == "a docs page" else PAGE
    assert run(tree, GENERATOR[header]).returncode == 0
    image = image_of(tree, header)
    assert line.encode() not in image and harness_lines.found_lines(image) == []  # packed: not to be seen as it lies
    errs = harness_lines.problems({"cyd": image})
    assert errs and all(line[:20] in e for e in errs), errs


class BuildStopped(Exception):
    pass


class PioEnv(dict):
    """What pio_fresh_check.py asks of PlatformIO's construction environment."""

    def __init__(self, root: Path, dump: bool = False, clean: bool = False):
        super().__init__(PROJECT_DIR=str(root))
        self.IsIntegrationDump, self.IsCleanTarget = (lambda: dump), (lambda: clean)

    def Exit(self, code):  # noqa: N802 - SCons's name
        raise BuildStopped(code)


@pytest.mark.parametrize(
    ("source", "words"),
    [
        ("include/web/ui_js.h", "Try a different word."),
        ("include/web/ui_shell.h", "<title>"),
        ("docs/led-ux.md", " the "),
    ],
)
def test_a_device_build_stops_on_a_source_edited_without_its_generator(tree, capsys, source, words):
    """Review S2: no compiled file includes the fragments, so only this hook stands between an edit and a board that
    serves the page as it was."""
    pio_fresh_check.run(PioEnv(tree))  # fresh: the build goes on
    edit(tree / source, lambda t: t.replace(words, words + "x", 1))
    capsys.readouterr()
    with pytest.raises(BuildStopped) as stop:
        pio_fresh_check.run(PioEnv(tree))
    generator = "tools/gen_docs_pack.py" if source.startswith("docs/") else "tools/gen_web_page.py"
    assert stop.value.args == (1,) and f"python3 {generator}" in capsys.readouterr().out
    pio_fresh_check.run(PioEnv(tree, dump=True))  # an editor's project dump and a clean build nothing
    pio_fresh_check.run(PioEnv(tree, clean=True))


def test_every_device_env_runs_the_check_before_any_other_script():
    ini = check_engine_filter.PioIni(str(ROOT / "platformio.ini"))
    envs = ini.device_envs()
    assert len(envs) > 20
    for env in envs:
        assert ini.scripts(env)[0] == "pre:tools/pio_fresh_check.py", env


@pytest.mark.parametrize(
    "path",
    [".github/workflows/release.yml", ".github/workflows/checks.yml", "tools/build_all.sh", ".pre-commit-config.yaml"],
)
def test_every_gate_list_runs_both_checks(path):
    text = (ROOT / path).read_text(encoding="utf-8")
    for generator in set(GENERATOR.values()):
        assert f"python3 {generator} --check" in text, (path, generator)


@pytest.mark.parametrize(
    "check_cmd",
    ["tools/webui_concat_check.py", "tools/gen_web_page.py --check", "tools/gen_docs_pack.py --check"]
    + ["tools/check_no_native_dialogs.py", "nimbusd/tools/gen_webui.py --check"],
)
def test_no_check_depends_on_the_machines_encoding(check_cmd):
    """Review S4: the sources are UTF-8. A machine whose default is not (here plain ASCII) reads the same page."""
    env = {**os.environ, "LC_ALL": "C", "PYTHONUTF8": "0", "PYTHONCOERCECLOCALE": "0"}
    r = subprocess.run([sys.executable, *check_cmd.split()], cwd=ROOT, env=env, capture_output=True, timeout=120)
    assert r.returncode == 0, (r.stdout + r.stderr).decode(errors="replace")


def test_unpack_takes_only_whole_members():
    blob = gz_embed.pack(b"some text " * 50)
    assert gz_embed.unpack(blob) == b"some text " * 50
    assert gz_embed.split(blob * 3) == [blob] * 3
    for bad in (blob[:-1], blob + b"\0", b"\x1f\x8b\x08\x00\x01" + blob[5:], blob[:-8] + b"\0" * 8, b""):
        with pytest.raises(ValueError):
            gz_embed.unpack(bad)
    assert gz_embed.members(b"\xe9junk" + blob + b"\0" * 9 + blob[: len(blob) // 2] + blob) == [b"some text " * 50] * 2
