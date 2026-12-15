"""Every line the connector sign-in shows on the Connectors page fits its buffer whole (lane E2-COPYB, second read
copyb2-01).

A sign-in failure reaches the page through fail() -> s_flow.error -> s_snapErr[192] -> statusJson's err[192]; setBuf
cuts it to 191 bytes, so a longer line loses its next step and its "(ref K0x)". This test reads every fail() call in
src/agent/connectors.cpp whose argument is a string literal (adjacent literals joined) or one of the kSignIn*
constants, and fails any that is over 191 bytes. The constants also carry a static_assert in the source.
"""

import os
import re

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SOURCE = "src/agent/connectors.cpp"
LIMIT = 191   # bytes of text in a 192-byte buffer with its end
LITERALS = re.compile(r'((?:"(?:[^"\\]|\\.)*"\s*)+)')


def joined(text: str) -> str:
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', text)
    return bytes("".join(parts), "utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")


def fail_lines(src: str) -> "list[tuple[str, str]]":
    out = []
    consts = {}
    for m in re.finditer(r"constexpr char (kSignIn\w+)\[\]\s*=\s*" + LITERALS.pattern + ";", src):
        consts[m.group(1)] = joined(m.group(2))
    for m in re.finditer(r"\bfail\(\s*", src):
        rest = src[m.end():]
        lit = LITERALS.match(rest)
        if lit:
            out.append(("literal", joined(lit.group(1))))
            continue
        name = re.match(r"(\w+)", rest)
        if name and name.group(1) in consts:
            out.append((name.group(1), consts[name.group(1)]))
    for name, text in consts.items():
        out.append((name, text))
    return out


def test_every_sign_in_line_fits_the_page_buffer():
    with open(os.path.join(REPO, SOURCE), encoding="utf-8") as f:
        src = f.read()
    lines = fail_lines(src)
    assert len(lines) >= 12, "the fail() calls were not found"
    long = [f"{n}: {len(t.encode())} B: {t}" for n, t in lines if len(t.encode()) > LIMIT]
    assert not long, "\n".join(long)


def test_the_check_fails_a_line_one_byte_too_long():
    src = 'constexpr char kSignInX[] = "' + "x" * 192 + '";\nvoid a() { fail("ok"); fail(kSignInX); }'
    lines = fail_lines(src)
    assert any(len(t) > LIMIT for _, t in lines)
