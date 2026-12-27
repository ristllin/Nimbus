#!/usr/bin/env python3
"""Release gate: the web page's script names nothing that does not exist, and drops no error unseen.

From 6.0.0 to 6.4.1 applyState read a variable that a cleanup had removed. The page's loaders end in an empty catch, so
nobody saw it, and every control wired after that line did nothing: Save for the device name, the timezone and the day
start, Sync now, the battery-mode values (lane E2-PAGE1). A browser test finds that only on the screen it opens; this
reads the whole script.

For each engine's page, as tools/gen_web_page.py assembles it, the check runs `node --check` and then
page_script_scan.cjs, which reports a name declared nowhere, an element that is used and exists nowhere, and a catch
clause that ignores its error. Node is needed and nothing else: the parser is the one Node carries. Without Node the
check fails, it is never skipped.

Usage, from the repo root:
    python3 tools/release_gate/check_page_script.py
Exit 0 = clean.
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import gen_web_page  # noqa: E402  (tools/, on the path above)

SCAN = os.path.join(HERE, "page_script_scan.cjs")


def findings(html: str, js: str) -> "list[str]":
    with tempfile.TemporaryDirectory() as d:
        script, page = os.path.join(d, "app.js"), os.path.join(d, "page.html")
        for path, text in ((script, js), (page, html)):
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
        for cmd in (["node", "--check", script], ["node", "--expose-internals", SCAN, script, page]):
            try:
                r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            except FileNotFoundError:
                return ["node is not installed: the page's script was not checked"]
            if r.returncode:
                return [(r.stderr or r.stdout).strip()]
        return r.stdout.splitlines()


def main(argv: "list[str]") -> int:
    bad = 0
    for engine in (2, 1):
        html, js = gen_web_page.bodies(engine)
        lines = js.splitlines()
        for f in findings(html, js):
            n = f.split(":", 1)[0]
            src = lines[int(n) - 1].strip()[:110] if n.isdigit() and int(n) else ""
            print(f"FAIL: engine {engine} app.js:{f}\n    {src}")
            bad += 1
    print(f"page script: {'FAIL' if bad else 'OK'}: {bad} finding(s) over both engines' pages")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
