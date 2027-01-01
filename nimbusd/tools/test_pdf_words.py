#!/usr/bin/env python3
"""The program that src/hosted_docs.h sends to Cumulo's sandbox for the words of a PDF, run here with a stand-in for pypdf
(lane E2-HAB1). pypdf itself is only in the sandbox: what it does with a real file is not tested here."""

import ast
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

HEADER = pathlib.Path(__file__).resolve().parents[1] / "src" / "hosted_docs.h"

# in.pdf is Python here: what the stand-in does. `pages`: a text each, or an exception it raises.
PYPDF = """
class DependencyError(Exception):
    pass


class Page:
    def __init__(self, text):
        self.text = text

    def extract_text(self):
        if isinstance(self.text, type):
            raise self.text("no")
        return self.text


class PdfReader:
    def __init__(self, path):
        has = {"DependencyError": DependencyError}
        exec(open(path, encoding="utf-8").read(), has)
        if "raises" in has:
            raise has["raises"]("no")
        self.is_encrypted = "password" in has
        self.password = has.get("password")
        self.pages = [Page(t) for t in has.get("pages", [])]

    def decrypt(self, word):
        if isinstance(self.password, type):
            raise self.password("no")
        return 1 if word == self.password else 0
"""


def script():
    body = HEADER.read_text(encoding="utf-8").split("static const char* script() {", 1)[1].split("\n  }\n", 1)[0]
    return "".join(ast.literal_eval(s) for s in re.findall(r'"(?:[^"\\]|\\.)*"', body))


class Words(unittest.TestCase):
    def read(self, pdf):
        with tempfile.TemporaryDirectory() as folder:
            at = pathlib.Path(folder)
            (at / "pypdf.py").write_text(PYPDF, encoding="utf-8")
            (at / "in.pdf").write_text(pdf, encoding="utf-8")
            (at / "code.py").write_text(script(), encoding="utf-8")
            r = subprocess.run([sys.executable, "code.py"], cwd=folder, capture_output=True, text=True, timeout=60)
            out = at / "out.txt"
            return r.returncode, r.stdout.strip(), out.read_bytes().decode("utf-8") if out.exists() else None

    def test_pages_in_order(self):
        code, size, out = self.read("pages = ['One\\n', None, ' Dr\u00fc\u0416\\x00 ']")
        self.assertEqual((code, size), (0, "9"))
        self.assertEqual(out, "--- page 1 of 3 ---\nOne\n--- page 2 of 3 ---\n\n--- page 3 of 3 ---\nDr\u00fc\u0416\n")

    def test_a_scan_has_no_words(self):
        self.assertEqual(self.read("pages = ['', None]")[:2], (0, "0"))

    def test_locked(self):
        self.assertEqual(self.read("password = 'x'\npages = ['a']")[0], 3)
        self.assertEqual(self.read("password = DependencyError\npages = ['a']")[0], 3)
        self.assertEqual(self.read("password = ''\npages = ['a']")[:2], (0, "1"), "one that opens without a word is read")

    def test_damaged(self):
        self.assertEqual(self.read("raises = ValueError")[0], 4)
        self.assertEqual(self.read("pages = [ValueError, KeyError]")[0], 4)

    def test_one_page_that_cannot_be_read_is_named(self):
        code, size, out = self.read("pages = ['a', ValueError, 'b']")
        self.assertEqual((code, size), (0, "2"))
        self.assertIn("--- page 2 of 3 (not readable) ---\n\n--- page 3 of 3 ---\nb", out)

    def test_out_of_memory_says_nothing_of_the_file(self):
        self.assertNotIn(self.read("raises = MemoryError")[0], (0, 3, 4, 5))
        code, _, out = self.read("pages = ['a', MemoryError]")
        self.assertNotIn(code, (0, 3, 4, 5))
        self.assertIn("a", out, "what it had is there")

    def test_bytes_are_counted_not_letters(self):
        code, _, out = self.read("pages = ['\u4e2d' * 3000000, 'b']")
        self.assertEqual(code, 5)
        self.assertLess(len(out.encode("utf-8")), 4000100)
        self.assertNotIn("page 2", out)

    def test_half_a_sign_does_not_stop_it(self):
        code, _, out = self.read("pages = [chr(0xD800) + 'a']")
        self.assertEqual(code, 0)
        self.assertIn("?a", out)


if __name__ == "__main__":
    unittest.main()
