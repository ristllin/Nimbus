"""Lane E2-SIZE1: the device's own inflater (lib/core/src/inflate.cpp) against zlib, and on damaged input.

The docs pack rides the image as gzip blocks that nimbus::gz::unpack opens. It is built here with the address and
undefined-behaviour sanitizers and fed (a) random data packed by zlib as stored, fixed and dynamic blocks, which it
must return byte for byte, and (b) the same members truncated, bit-flipped, overwritten and with random bytes for a
body, where the only allowed answers are "nothing" and the exact text: never a partial or changed text, never a read
or write outside its buffers (the sanitizer ends the run), never an endless loop (the run has a time limit).
"""

from __future__ import annotations

import random
import struct
import subprocess
import sys
import zlib
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import gz_embed  # noqa: E402

BLOCK = 16 * 1024
WORDS = "the device reads a page of its own documents from flash and answers the owner".split()


@pytest.fixture(scope="module")
def driver(tmp_path_factory):
    exe = tmp_path_factory.mktemp("inflate") / "driver"
    cmd = ["c++", "-std=gnu++17", "-O1", "-g", "-Wall", "-Werror", "-fsanitize=address,undefined"]
    cmd += [
        "-fno-sanitize-recover=all",
        f"-I{ROOT}/lib/core/include",
        str(Path(__file__).with_name("inflate_driver.cpp")),
    ]
    subprocess.run([*cmd, f"{ROOT}/lib/core/src/inflate.cpp", "-o", str(exe)], check=True, timeout=300)

    def run(cases: "list[tuple[bytes, int]]") -> "list[bytes]":
        feed = b"".join(struct.pack("<II", len(blob), cap) + blob for blob, cap in cases)
        r = subprocess.run([str(exe)], input=feed, capture_output=True, timeout=600)
        assert r.returncode == 0, r.stderr.decode(errors="replace")[-3000:]
        out, at = [], 0
        while at < len(r.stdout):
            n = struct.unpack_from("<I", r.stdout, at)[0]
            out.append(r.stdout[at + 4 : at + 4 + n])
            at += 4 + n
        assert len(out) == len(cases)
        return out

    return run


def member(data: bytes, level: int = 9, strategy: int = zlib.Z_DEFAULT_STRATEGY, flush_every: int = 0) -> bytes:
    c = zlib.compressobj(level, zlib.DEFLATED, -15, 9, strategy)
    body = b""
    step = flush_every or max(len(data), 1)
    for i in range(0, len(data), step):
        body += c.compress(data[i : i + step])
        if flush_every:
            body += c.flush(zlib.Z_FULL_FLUSH)  # several blocks, and an empty stored one between them
    return gz_embed.HEAD + body + c.flush() + struct.pack("<II", zlib.crc32(data), len(data))


def first_block_type(blob: bytes) -> int:
    return blob[len(gz_embed.HEAD)] >> 1 & 3


def samples(rng: random.Random) -> "list[bytes]":
    """Text, noise, runs and skewed bytes, of sizes from one byte to a whole block."""
    out = []
    for n in (1, 2, 3, 7, 40, 257, 258, 259, 1000, 4097, BLOCK - 1, BLOCK):
        out.append(rng.randbytes(n))
        out.append(" ".join(rng.choice(WORDS) for _ in range(n)).encode()[:n])
        out.append(bytes([rng.randrange(256)]) * n)
        out.append(bytes(min(int(rng.expovariate(0.08)), 255) for _ in range(n)))
    return out


def members(rng: random.Random) -> "list[tuple[bytes, bytes]]":
    kinds = [
        (0, zlib.Z_DEFAULT_STRATEGY),
        (9, zlib.Z_FIXED),
        (9, zlib.Z_DEFAULT_STRATEGY),
        (1, zlib.Z_DEFAULT_STRATEGY),
    ]
    kinds += [(9, zlib.Z_HUFFMAN_ONLY), (6, zlib.Z_RLE)]
    out = []
    for data in samples(rng):
        out += [(member(data, level, strategy), data) for level, strategy in kinds]
        out.append((member(data, flush_every=len(data) // 3 + 1), data))
    return out


@pytest.mark.parametrize("seed", range(4))
def test_random_data_of_every_block_type_comes_back_whole(driver, seed):
    cases = members(random.Random(seed))
    assert {first_block_type(b) for b, _ in cases} == {0, 1, 2}  # stored, fixed, dynamic
    got = driver([(b, len(d)) for b, d in cases])
    assert all(g == d for g, (_, d) in zip(got, cases))
    # A buffer one byte short is refused, a larger one is fine.
    assert not any(driver([(b, len(d) - 1) for b, d in cases]))
    assert all(g == d for g, (_, d) in zip(driver([(b, len(d) + 9) for b, d in cases]), cases))


def damaged(rng: random.Random, blob: bytes) -> "list[bytes]":
    out = [
        blob[:n]
        for n in sorted({0, 1, 9, 10, 17, 18, 19, len(blob) - 1, *(rng.randrange(len(blob)) for _ in range(12))})
    ]
    for _ in range(40):
        b = bytearray(blob)
        for _ in range(rng.choice((1, 1, 1, 2, 5))):
            b[rng.randrange(len(b))] ^= 1 << rng.randrange(8)
        out.append(bytes(b))
    for _ in range(8):  # a run of the stream overwritten, and a stream of noise under a true head and tail
        b = bytearray(blob)
        at = rng.randrange(len(b))
        b[at : at + 6] = rng.randbytes(len(b[at : at + 6]))
        out.append(bytes(b))
        out.append(blob[:10] + rng.randbytes(max(len(blob) - 18, 1)) + blob[-8:])
    out.append(blob + b"\0")
    return out


@pytest.mark.parametrize("seed", range(4))
def test_damaged_input_gives_nothing_or_the_exact_text(driver, seed):
    rng = random.Random(100 + seed)
    cases = [(bad, data) for blob, data in members(rng) for bad in damaged(rng, blob)]
    # The size a damaged member states may be any number: the caller's buffer stays the bound.
    got = driver([(bad, BLOCK) for bad, _ in cases])
    wrong = [i for i, (g, (_, data)) in enumerate(zip(got, cases)) if g and g != data]
    assert not wrong, f"{len(wrong)} of {len(cases)} damaged members came back as another text"
    assert sum(1 for g in got if not g) > len(cases) * 0.9  # the damage is real


def test_every_cut_and_every_flipped_bit_of_one_docs_block(driver):
    """Exhaustive on one real block of the shipped pack: its shortest one."""
    header = (ROOT / "lib/core/include/nimbus/docs_pack_e2_gz.h").read_text(encoding="utf-8")
    blob = min(gz_embed.split(gz_embed.arrays(header)[0][1]), key=len)
    text = gz_embed.unpack(blob)
    cuts = driver([(blob[:n], BLOCK) for n in range(len(blob))])
    assert not any(cuts)
    flips = []
    for bit in range(len(blob) * 8):
        b = bytearray(blob)
        b[bit // 8] ^= 1 << (bit % 8)
        flips.append((bytes(b), BLOCK))
    got = [g for i in range(0, len(flips), 4096) for g in driver(flips[i : i + 4096])]
    assert all(g in (b"", text) for g in got)
