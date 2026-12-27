#!/usr/bin/env python3
"""Offline tests of the move tool's own parts. The proof itself is vn_move.py: it needs the daemons.

Run: python3 tools/vn_move/test_vn_move.py
"""

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import daemons  # noqa: E402
import provider  # noqa: E402
import talk  # noqa: E402
import vn_move  # noqa: E402


def at(version: str, path: str) -> str:
    r = subprocess.run(
        ["git", "-C", str(daemons.REPO), "show", f"{version}:{path}"], stdout=subprocess.PIPE, check=True
    )
    return r.stdout.decode("utf-8")


class OldReleases(unittest.TestCase):
    """Every release of daemons.OLD, read from the history: its copy can be built and is changed in one place."""

    def test_one_place_writes_an_address(self):
        for v in daemons.OLD:
            old = at(v, "nimbusd/src/daemon_http.h")
            new = daemons.point_at_stand_in(old)
            with self.subTest(v):
                self.assertIn('std::getenv("VNMOVE_PROVIDER")', new)
                changed = [n for o, n in zip(old.splitlines(), new.splitlines()[-len(old.splitlines()) :]) if o != n]
                self.assertEqual(len(changed), 2)  # the two lines of that one expression

    def test_a_source_without_that_place_is_refused(self):
        with self.assertRaises(ValueError):
            daemons.point_at_stand_in("int main() {}")

    def test_the_images_are_built_without_their_tests_from_the_copied_folders(self):
        for v in daemons.OLD:
            text = at(v, "nimbusd/Dockerfile")
            cut = daemons.without_tests(text)
            with self.subTest(v):
                self.assertRegex(text, r"(?m)^RUN make .* test$")
                self.assertEqual(re.findall(r"^RUN make .*", cut, re.M), ['RUN make clean && make -j"$(nproc)" daemon'])
                for source in re.findall(r"^COPY (?!--)(\S+) ", text, re.M):
                    self.assertTrue(source.startswith(daemons.CONTEXT), source)
                self.assertRegex(daemons.pinned(text, "SOLIDE_DRIVERS_REF"), r"^v\d")

    def test_this_release_is_built_from_the_copied_folders_too(self):
        text = (daemons.REPO / "nimbusd" / "Dockerfile").read_text(encoding="utf-8")
        self.assertIn('RUN make clean && make -j"$(nproc)" daemon\n', daemons.without_tests(text))
        for source in re.findall(r"^COPY (?!--)(\S+) ", text, re.M):
            self.assertTrue(source.startswith(daemons.CONTEXT), source)

    def test_a_dockerfile_with_another_build_step_is_refused(self):
        with self.assertRaises(ValueError):
            daemons.without_tests("FROM x\nRUN make all\n")


class Workflow(unittest.TestCase):
    """.github/workflows/vn-move.yml runs every image, every data set and both runners: a new one cannot be left out."""

    def test_the_matrix_names_them_all(self):
        text = (daemons.REPO / ".github" / "workflows" / "vn-move.yml").read_text(encoding="utf-8")
        lists = {}
        for key, body in re.findall(r"^        (\w+):\n((?:          - .*\n)+)", text, re.M):
            lists[key] = [line.strip()[2:].strip('"') for line in body.splitlines()]
        self.assertEqual(lists["version"], [*daemons.OLD, daemons.NEW])
        self.assertEqual(lists["data"], ["new instance", *talk.lives(300)])
        self.assertEqual(lists["runner"], ["docker", "taken-out"])
        for option in ("--turns", "--kills"):  # the same amount as here, not a smaller one
            self.assertNotIn(option, text)


class StandIn(unittest.TestCase):
    def ask(self, text: str, tools: bool = True) -> list:
        p = provider.Provider()
        self.addCleanup(p.close)
        body = {"messages": [{"role": "user", "content": text}]} | ({"tools": [{"name": "search"}]} if tools else {})
        return p._messages(body)["content"]

    def test_a_message_can_order_a_tool(self):
        got = self.ask(talk.order("search", query="walnut"))
        self.assertEqual(
            [(c["name"], c["input"]) for c in got if c["type"] == "tool_use"], [("search", {"query": "walnut"})]
        )

    def test_a_request_without_tools_gets_words(self):
        self.assertEqual({c["type"] for c in self.ask(talk.order("search", query="walnut"), tools=False)}, {"text"})

    def test_the_same_words_give_the_same_vector(self):
        self.assertEqual(provider.words_vector("the blue folder"), provider.words_vector("The  blue folder!"))


class Reading(unittest.TestCase):
    def test_the_history_is_the_files_order_and_only_the_owners_words(self):
        with tempfile.TemporaryDirectory() as t:
            day = Path(t) / "mem" / "episodic"
            day.mkdir(parents=True)
            row = {"id": "", "ts": 1, "kind": "message"}
            rows = [
                dict(row, sid="owner", role="user", text="second day"),
                dict(row, sid="777", role="user", text="Sam"),
            ]
            (day / "2026-12-02.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            rows = [
                dict(row, sid="555", role="user", text="first day"),
                dict(row, sid="owner", role="tool", kind="tool", text="x"),
            ]
            (day / "2026-12-01.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            (day / "sessions.jsonl").write_text("{}\n")
            got = vn_move.turns(vn_move.history(Path(t), ("owner", "555")))
        self.assertEqual(got, [("user", "first day"), ("user", "second day")])

    def test_only_the_owners_summary_mark_counts_as_summarized(self):
        """v5.2.1's record: a number beside the time is the last row of the summary, one beside the turns is not."""
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp)
            (data / "mem" / "episodic").mkdir(parents=True)
            rows = [
                {"id": f"m{n:08x}", "sid": "owner", "kind": "message", "role": "user", "text": f"{n}"}
                for n in range(1, 7)
            ]
            (data / "mem" / "episodic" / "2026-12-25.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            fold = data / "mem" / "chatsum.txt"
            other = "555\x1f9\x1f1\x1f7;m00000005\x1f0\x1f0\x1f0\x1fsomebody else's\x1e"
            for owner, covered in (
                ("owner\x1f9\x1f1\x1f0\x1f4;m00000003\x1f0\x1f0\x1f\x1e", 0),
                ("owner\x1f9\x1f1\x1f7;m00000004\x1f4;m00000003\x1f0\x1f0\x1fthe lease\x1e", 4),
                ("", 0),
            ):
                fold.write_text(other + owner)
                self.assertEqual(vn_move.summarized(data, ("owner",)), covered, repr(owner))
            fold.unlink()
            self.assertEqual(vn_move.summarized(data, ("owner",)), 0)

    def test_two_lists_with_one_turn_moved_are_not_the_same(self):
        a = [("user", "one"), ("assistant", "two"), ("user", "three")]
        b = [a[0], a[2], a[1]]
        self.assertNotEqual(vn_move.list_mark(a), vn_move.list_mark(b))
        self.assertIn("at 1", vn_move.first_difference(a, b))

    def test_a_photo_is_the_same_turn_however_an_engine_says_to_see_it_again(self):
        label = "[image 1/1 ref=8219f7a61177f370] "
        forms = (
            "(kept; image.look shows it)",
            '(seen in its turn; view id="p8219" shows it)',
            "(attached: the photo itself is here)",
        )
        self.assertEqual({vn_move.words(label + f) for f in forms}, {label + "(a photo)"})


if __name__ == "__main__":
    unittest.main()
