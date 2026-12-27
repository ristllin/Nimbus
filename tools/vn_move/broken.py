#!/usr/bin/env python3
"""The proof of the proof: this release with one thing broken at a time (faults.py), and vn_move has to find each.

  python3 tools/vn_move/broken.py --work DIR --drivers ../solide-drivers
  ... --only "the limit is off"        one fault
  ... --runner taken-out --images DIR  with images that vn_move.py --build made (v5.2.1, b6f9802, v4.5.13 and broken)

First the same copy runs with nothing broken: there everything has to pass. Exit code 0: that, and every fault was found.
"""

from __future__ import annotations

import sys
from collections.abc import Callable

import cases
import daemons
import talk
import vn_move
from daemons import BROKEN, NEW
from faults import FAULTS, SWITCH
from provider import Provider

LIFE = "v5.2.1"  # the release with the most to lose


def main(argv: list[str]) -> int:
    a = vn_move.options(["--turns", "30", "--kills", "0", *argv])
    faults = [f for f in FAULTS if not a.only or f.name in a.only]
    provider = Provider()
    runner = vn_move.Runner(a, provider, {*daemons.OLD, BROKEN})
    runner.programs[NEW] = runner.programs[BROKEN]
    proof = vn_move.Proof(LIFE, talk.lives(a.turns)[LIFE], runner, a.kills)
    proof.make()

    def run(data: str) -> Callable[[], str]:
        return proof.moves if data == LIFE else lambda: cases.CASES[data][0](runner)

    def outcome(name: str, data: str) -> str:
        """What the proof says about `data` while `name` is broken; "" when it passes."""
        print(f"== {name or 'nothing is broken'} ({data})", flush=True)
        provider.clear()
        runner.extra = {SWITCH: name} if name else {}
        try:
            run(data)()
        except (vn_move.Failed, RuntimeError) as e:
            daemons.end_all()
            return str(e)
        return ""

    wrong = []
    for data in dict.fromkeys(f.data for f in faults):
        said = outcome("", data)
        print(f"  {'passes' if not said else 'FAILS WITH NOTHING BROKEN: ' + said}", flush=True)
        wrong += [data] if said else []
    for f in faults:
        said = outcome(f.name, f.data)
        print(f"  {'found: ' + said[:200] if said else 'NOT FOUND'}", flush=True)
        wrong += [] if said else [f.name]
    print(f"\n{len(faults)} faults, {len(wrong)} wrong: {wrong}")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
