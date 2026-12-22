#!/usr/bin/env python3
"""webui_concat_check - assert the web UI fragment set is well-formed.

The config page is served as the ordered concatenation of the PROGMEM
fragments in include/web/ui_*.h (see include/web_pages.h). This check:

  1. extracts each fragment's raw-string payload,
  2. re-concatenates them in the manifest's order,
  3. asserts basic page invariants that a bad split/edit would break
     (single <script> pair, every pane div present, tab bar present,
     balanced R"=====( ... )====="),
  4. optionally byte-compares against a blessed snapshot
     (tools/webui_page.snapshot - refresh with --bless after an
     INTENTIONAL page change).

Run from the repo root:  python3 tools/webui_concat_check.py [--bless]
Exit 0 = OK.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "include" / "web_pages.h"
SNAPSHOT = ROOT / "tools" / "webui_page.snapshot"

# A fragment may be several adjacent raw-string literals (the compiler joins them): ui_js.h
# keeps its comments as C++ comments between literals so app.js does not carry them.
RAWSTR = re.compile(r'R"=====\((.*?)\)====="', re.S)


def fragment_payload(path: Path) -> str:
    m = RAWSTR.findall(path.read_text(encoding="utf-8"))
    if not m:
        sys.exit(f"FAIL: no raw-string payload in {path}")
    return "".join(m)


def fragment_order() -> list[str]:
    """The fragment list from web_pages.h, cross-checked include-order vs parts-order."""
    manifest = MANIFEST.read_text(encoding="utf-8")
    order = re.findall(r'#include "web/(ui_\w+)\.h"', manifest)
    if not order:
        sys.exit("FAIL: no fragment includes in web_pages.h")
    listed = re.search(r"CONFIG_HTML_PARTS\[\]\s*=\s*\{([^}]*)\}", manifest)
    if not listed:
        sys.exit("FAIL: CONFIG_HTML_PARTS list missing from web_pages.h")
    idents = [t.strip() for t in listed.group(1).split(",") if t.strip()]
    if [i.lower() for i in idents] != order:
        sys.exit(f"FAIL: include order {order} != parts order {idents}")
    return order


def main() -> None:
    order = fragment_order()

    page = "".join(fragment_payload(ROOT / "include" / "web" / f"{n}.h") for n in order)

    # Structural invariants a bad split or edit would break. (CUM-25: the nav is a
    # five-destination sidebar - Home/Chat/Memory/Assistant/Device - where each
    # destination shows one or more of these pane divs; every inner element id is
    # preserved so ui_js.h wiring works unchanged. The old standalone Sessions
    # (pane-fleet) folded into Home/pane-dash.)
    panes = ["dash", "chat", "mem", "harness", "usage", "gov", "set"]
    dests = ["home", "chat", "memory", "assistant", "device"]
    checks = {
        "<!doctype html>": page.lower().startswith("<!doctype html>"),
        "one <script>": page.count("<script>") == 1,
        "one </script>": page.count("</script>") == 1,
        "nav bar": 'class=tabs>' in page,
        "5 destinations": all(("data-p=" + d) in page for d in dests),
        "panes present": all(("id=pane-" + p) in page for p in panes),
        "ring sim": "id=ringsim" in page,
    }
    bad = [k for k, ok in checks.items() if not ok]
    if bad:
        sys.exit(f"FAIL: page invariants broken: {bad}")

    # CUM-565: the device serves the page script as its own response (GET app.js,
    # lib/core/include/nimbus/net/page_split.h): the LAST fragment must be exactly
    # <script>...</script> plus a newline, or the device falls back to one ~375 KB
    # response that no longer fits the cloud relay's buffer.
    last = fragment_payload(ROOT / "include" / "web" / f"{order[-1]}.h")
    if not (last.startswith("<script>") and last.endswith("</script>\n")):
        sys.exit(
            f"FAIL: the last fragment ({order[-1]}) must be exactly <script>...</script> "
            "and a newline (the device serves it as GET app.js)"
        )

    # No native browser dialogs on the web surface - they block the page and look
    # nothing like the app; the whole UI uses the styled in-app modal (CUM-266).
    # Shares the scanner with tools/check_no_native_dialogs.py (the empty-allowlist
    # gate) so the two can never drift.
    from check_no_native_dialogs import find_native_dialogs

    native = find_native_dialogs(page)
    if native:
        where = ", ".join(f"{call!r}@page-line {ln}" for ln, call in native[:5])
        sys.exit(
            f"FAIL: {len(native)} native dialog call(s) in the assembled page "
            f"({where}) - use uiConfirm/uiPrompt/uiAlert (CUM-266)"
        )

    if "--bless" in sys.argv:
        SNAPSHOT.write_text(page, encoding="utf-8")
        print(f"blessed snapshot ({len(page)} bytes)")
        return
    if SNAPSHOT.exists():
        if SNAPSHOT.read_text(encoding="utf-8") != page:
            sys.exit("FAIL: page differs from blessed snapshot (intentional? re-bless with --bless)")
        print(f"OK: {len(order)} fragments, {len(page)} bytes, snapshot match")
    else:
        print(f"OK: {len(order)} fragments, {len(page)} bytes (no snapshot)")


if __name__ == "__main__":
    main()
