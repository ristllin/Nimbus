"""gz_embed - gzip bytes inside a generated C++ header, shared by the generators that write them
(tools/gen_web_page.py, tools/gen_docs_pack.py, tools/sounds/embed_basic.py) and the gates that read them back.

The same text always gives the same header: the gzip head is written here with a zero time stamp, and a stream
that already unpacks to the wanted text is kept as it is. The second half matters because two zlib builds may pack
the same text into different bytes: a regeneration on another machine then changes nothing, and a `--check`
compares what the bytes unpack to (and every character around them), never the packer's own choices.
"""

from __future__ import annotations

import re
import struct
import zlib

# Method 8 (deflate), no flags, time stamp 0, "best compression", system "unknown".
HEAD = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff"
_ARRAY = re.compile(r"const uint8_t (\w+)\[\] = \{\n([0-9,\n]*)\};")


def pack(data: bytes, strategy: int = zlib.Z_DEFAULT_STRATEGY) -> bytes:
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9, strategy)
    return HEAD + c.compress(data) + c.flush() + struct.pack("<II", zlib.crc32(data), len(data))


def unpack(blob: bytes) -> bytes:
    """The text of one member written by pack(). ValueError on anything else: a damaged stream, a wrong checksum
    or size, bytes left over, another head."""
    if not blob.startswith(HEAD):
        raise ValueError("not a gzip member with the fixed head (no time stamp)")
    d = zlib.decompressobj(-15)
    try:
        data = d.decompress(blob[len(HEAD) :])
    except zlib.error as e:
        raise ValueError(f"damaged: {e}") from e
    if not d.eof or d.unused_data != struct.pack("<II", zlib.crc32(data), len(data)):
        raise ValueError("cut short, bytes left over, or a wrong checksum or size")
    return data


def split(blob: bytes) -> "list[bytes]":
    """The members of a blob that is nothing but pack()'s members back to back. ValueError on anything else."""
    out = []
    while blob:
        d = zlib.decompressobj(-15)
        try:
            d.decompress(blob[len(HEAD) :])
        except zlib.error as e:
            raise ValueError(f"damaged: {e}") from e
        n = len(blob) - len(d.unused_data) + 8
        unpack(blob[:n])
        out.append(blob[:n])
        blob = blob[n:]
    return out


def packed_as(old: "bytes | None", data: bytes) -> bytes:
    """`old` when it already unpacks to `data`, else a new member."""
    try:
        if old is not None and unpack(old) == data:
            return old
    except ValueError:
        pass
    return pack(data)


def arrays(header: str) -> "list[tuple[str, bytes]]":
    """Every `const uint8_t name[] = {..};` of a generated header, in file order (none when a value is not a byte)."""
    try:
        return [
            (m.group(1), bytes(int(x) for x in m.group(2).replace("\n", "").split(",") if x))
            for m in _ARRAY.finditer(header)
        ]
    except ValueError:
        return []


def c_array(name: str, blob: bytes, storage: str = "static") -> str:
    rows = (",".join(map(str, blob[i : i + 32])) + ",\n" for i in range(0, len(blob), 32))
    return f"{storage} const uint8_t {name}[] = {{\n{''.join(rows)}}};"


def members(image: bytes) -> "list[bytes]":
    """The text of every member pack() wrote that a built image (or any bytes) holds."""
    out, at = [], image.find(HEAD)
    while at >= 0:
        d = zlib.decompressobj(-15)
        try:
            data = d.decompress(image[at + len(HEAD) :])
            if d.eof and d.unused_data[:8] == struct.pack("<II", zlib.crc32(data), len(data)):
                out.append(data)
        except zlib.error:
            pass  # ten bytes that only look like a head
        at = image.find(HEAD, at + 1)
    return out
