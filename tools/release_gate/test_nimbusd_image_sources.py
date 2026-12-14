"""The hosted daemon's image sees every firmware source the daemon includes (lane E2-CI1).

nimbusd/src/hosted_send.h includes ../../src/agent/tools_plain_send.h (lane E2-REP3). The native
`make -C nimbusd test` builds in the whole tree, so it found the header; nimbusd/Dockerfile copied lib,
include, nimbusd and test, not src, and the image build stopped at that include on every push from
012fef9d8 (24 Nov 2026) on. This test follows every quoted include from nimbusd/ into src/ (and on
through what those headers include from src/) and fails when the Dockerfile's build stage does not copy it.
"""

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
SOURCE_SUFFIXES = {".h", ".hpp", ".c", ".cc", ".cpp"}


def src_includes(repo: Path = REPO) -> set:
    """Every file under src/ reached by a quoted include from nimbusd/, as a repo-relative path."""
    src = (repo / "src").resolve()
    todo = [p for p in (repo / "nimbusd").rglob("*") if p.suffix in SOURCE_SUFFIXES]
    seen, found = set(), set()
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        seen.add(f)
        for name in INCLUDE.findall(f.read_text(encoding="utf-8", errors="replace")):
            target = (f.parent / name).resolve()
            if target.is_file() and src in target.parents:
                found.add(target.relative_to(repo.resolve()).as_posix())
                todo.append(target)
    return found


def copied_paths(dockerfile_text: str) -> set:
    """The repo-relative sources the build stage copies from the context (COPY <src> ./<same path>)."""
    build_stage = dockerfile_text.split("\nFROM ", 2)[1] if dockerfile_text.count("\nFROM ") else dockerfile_text
    out = set()
    for line in build_stage.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[0] == "COPY" and not parts[1].startswith("--"):
            src, dst = parts[1].rstrip("/"), parts[2].rstrip("/")
            if dst.lstrip("./") == src:  # copied to the same path under /src, where the include resolves
                out.add(src)
    return out


def uncopied(includes: set, copied: set) -> list:
    return sorted(i for i in includes if not any(i == c or i.startswith(c + "/") for c in copied))


def test_the_daemon_includes_something_from_src():
    # the walk is live: hosted_send.h reaches the device's send rules
    assert "src/agent/tools_plain_send.h" in src_includes()


def test_every_src_file_the_daemon_includes_is_copied_into_the_build_stage():
    dockerfile = (REPO / "nimbusd" / "Dockerfile").read_text(encoding="utf-8")
    assert uncopied(src_includes(), copied_paths(dockerfile)) == []


def test_the_dockerfile_before_the_cure_fails():
    # nimbusd/Dockerfile at 32f429a3c: lib, include, nimbusd and test, no src
    before = "FROM debian AS build\nCOPY lib ./lib\nCOPY include ./include\nCOPY nimbusd ./nimbusd\nCOPY test ./test\n"
    assert uncopied(src_includes(), copied_paths(before)) == ["src/agent/tools_plain_send.h"]
    assert uncopied({"src/agent/x.h"}, copied_paths(before + "COPY src ./src\n")) == []
