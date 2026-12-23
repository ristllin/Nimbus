#!/usr/bin/env python3
"""Where a turn's time went, from the rows a test board kept while `LAT on` was armed (src/sys/lat_trace.h).

  python3 tools/lat_report.py stacks.bin files.bin firmware.elf [--from MS --to MS] [--min MS] [--below NAME] [--deep]

  python3 tools/lat_report.py tls console.log

`tls`: the parts of the board's TLS handshakes, from the lines `LAT TLS ?` printed (src/sys/lat_tls.cpp): medians over the
dials of one host, one kind and one curve.

The two .bin files are GET /api/test/lat?what=stacks and ?what=files, taken after `LAT off`; the ELF is the one the
board runs. It prints the turn task's call tree with the milliseconds spent below each function (sampled every 10 ms),
and each file's opens, bytes and milliseconds. Times are the board's millis(), as in the log with `LOGMS on`.
"""

import argparse
import bisect
import json
import re
import statistics
import struct
import subprocess
import sys
from pathlib import Path

SAMPLE = struct.Struct("<3I60I")
FILEOP = struct.Struct("<7I2Hc11s64s")
# below these a call tree says nothing more about the product (use --deep for a file system's or TLS's own calls)
ENDS = re.compile(
    r"NetworkClientSecure::|^(fs::|VFS|esp_vfs|vfs_littlefs|lfs_|f_|delay$|__wrap_|xQueue|pthread_|mbedtls_|nvs_|esp_flash)"
)
OPS = {"r": "read", "w": "write", "a": "append", "x": "absent", "m": "rename", "d": "delete", "s": "stat"}


def pc_of(v: int) -> int:
    """a return address as the CPU keeps it (window bits on top) -> the call's own address"""
    return ((v & 0x3FFFFFFF) | 0x40000000 if v & 0x80000000 else v) - 3


def names(pcs, elf):
    """address -> the function there, by the ELF's symbol table (the app's own objects carry no line table)"""
    nm = Path.home() / ".platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-nm"
    out = subprocess.run([str(nm), "-nC", elf], capture_output=True, text=True, check=True).stdout
    at, fn = [], []
    for line in out.splitlines():
        m = re.match(r"([0-9a-f]{8}) [tTwW] (.+)", line)
        if m:
            at.append(int(m[1], 16))
            fn.append(short(m[2]))
    return {p: fn[bisect.bisect_right(at, p) - 1] if p >= at[0] else hex(p) for p in pcs}


def short(fn: str) -> str:
    fn = re.sub(r"\{lambda.*?\}", "{lambda}", fn)
    while "<" in fn:
        less = re.sub(r"<[^<>]*>", "", fn)
        if less == fn:
            break
        fn = less
    return re.sub(r"\(anonymous namespace\)::", "", fn).split("(")[0].strip()[-80:]


def tree(samples, nm, floor, below="", deep=False):
    root = {}
    for ms, end, pcs in samples:
        node = root
        path = [nm.get(pc_of(v), "?") for v in reversed(pcs) if v]
        if below:
            hit = [i for i, fn in enumerate(path) if below in fn]
            if not hit:
                continue
            path = path[hit[0] :]
        for fn in path:
            node = node.setdefault(fn, [0, {}])
            node[0] += end - ms
            node = node[1]
            if not deep and ENDS.search(fn):
                break

    def show(node, depth):
        for fn, (ms, below) in sorted(node.items(), key=lambda kv: -kv[1][0]):
            if ms < floor:
                continue
            kids = [v[0] for v in below.values()]
            if len(kids) == 1 and kids[0] == ms:  # a plain chain: only its last call tells something
                show(below, depth)
                continue
            print(f"{ms:7d} {'  ' * depth}{fn}")
            show(below, depth + 1)

    show(root, 0)


def text(b: bytes) -> str:
    return b.split(b"\0")[0].decode("utf-8", "replace")


def tls_dials(log: str) -> dict:
    """the dials of a console log, by (host, whole or short or failed, curve); one printed twice counts once. A dial with no
    host was not seen from its beginning (its setup and total mean nothing): refused, never a row of a table"""
    out, seen = {}, set()
    for line in log.splitlines():
        m = re.search(r"LAT TLS (\{.*\})\s*$", line)
        if m and m[1] not in seen:
            seen.add(m[1])
            d = json.loads(m[1])
            if not d["host"]:
                raise ValueError(f"a dial with no host, the profile did not see it begin: {m[1][:80]}")
            out.setdefault((d["host"], d["done"], d["curve"]), []).append(d)
    return out


def tls_parts(d: dict) -> list:
    """one dial's parts, (what, microseconds): they add up to the dial, `other` is what no part names"""
    work = {k: v[0] for k, v in d["steps"].items()}
    sigs = [s for s in d["sigs"] if s[0] == "chain"]
    parts = [("the name", d["name"]), ("TCP", d["tcp"]), ("the client's setup", d["setup"])]
    parts += [(f"wait: {k}", v[1]) for k, v in d["steps"].items() if v[1]]
    parts.append(("our hello", work.get("client hello", 0)))
    parts.append((f"{d['certs']} certificates read", d["parse"]))
    parts += [(f"chain signature {i + 1}: {s[1]} {s[2]}", s[3]) for i, s in enumerate(sigs)]
    rest = work.get("certificate", 0) - d["parse"] - sum(s[3] for s in sigs)
    parts.append(("the chain's names and hashes and the roots' search", rest))
    parts += [(f"the server's signature: {s[1]} {s[2]}", s[3]) for s in d["sigs"] if s[0] == "key"]
    parts += [(f"our key on {d['curve']}", d["make"]), ("the secret", d["secret"])]
    total = d["name"] + d["tcp"] + d["setup"] + d["all"]
    return parts + [("other", total - sum(us for _, us in parts)), ("all of it", total)]


def tls_columns(dials: list) -> list:
    """(what, its milliseconds in the dials that have it), in the order of a dial: a part met late stands after its neighbour"""
    order, by = [], {}
    for d in dials:
        before = None
        for what, us in tls_parts(d):
            if what not in by:
                order.insert(order.index(before) + 1 if before else 0, what)
            by.setdefault(what, []).append(us / 1000)
            before = what
    return [(what, by[what]) for what in order]


def tls_row(what: str, v: list, dials: int) -> str:
    """no wait is a wait of 0; any other part that only some dials have (another chain) says how many"""
    some = ""
    if what.startswith("wait: "):
        v = v + [0] * (dials - len(v))
    elif len(v) < dials:
        some = f" ({len(v)} of {dials})"
    return f"  {statistics.median(v):8.1f} ({min(v):.1f}, {max(v):.1f})  {what}{some}"


def tls_table(log: str) -> str:
    out = []
    for (host, done, curve), dials in sorted(tls_dials(log).items()):
        out.append(f"{host}, {done}, {curve}: median of {len(dials)}, ms (smallest, largest)")
        out += [tls_row(what, v, len(dials)) for what, v in tls_columns(dials)]
        blocks = statistics.median(d["blocks"] for d in dials)
        out.append(f"  {blocks:8.0f} blocks taken, {statistics.median(d['small'] for d in dials):.0f} of 128 B or less")
    return "\n".join(out)


def main() -> None:
    a = argparse.ArgumentParser()
    a.add_argument("stacks"), a.add_argument("files"), a.add_argument("elf")
    a.add_argument("--from", dest="lo", type=int, default=0)
    a.add_argument("--to", dest="hi", type=int, default=1 << 32)
    a.add_argument("--min", type=int, default=50)
    a.add_argument("--below", default="", help="only the tree below the first function whose name holds this")
    a.add_argument("--deep", action="store_true", help="go on below the file system, TLS and waits")
    a = a.parse_args()
    raw = [
        SAMPLE.unpack_from(b, i)
        for b in [Path(a.stacks).read_bytes()]
        for i in range(0, len(b) - SAMPLE.size + 1, SAMPLE.size)
    ]
    rows = []
    for k, s in enumerate(raw):
        end = raw[k + 1][0] if k + 1 < len(raw) else s[1] + 10
        lo, hi = max(s[0], a.lo), min(end, a.hi)
        if hi > lo:
            rows.append((lo, hi, s[3:]))
    nm = names({pc_of(v) for r in rows for v in r[2] if v}, a.elf)
    print(f"the turn task, {sum(r[1] - r[0] for r in rows)} ms in {len(rows)} places")
    tree(rows, nm, a.min, a.below, a.deep)
    by = {}
    for b in [Path(a.files).read_bytes()]:
        for i in range(0, len(b) - FILEOP.size + 1, FILEOP.size):
            ms, ou, ru, wu, cu, rb, wb, nr, nw, op, task, path = FILEOP.unpack_from(b, i)
            if a.lo <= ms < a.hi:
                d = by.setdefault((text(task), OPS.get(op.decode(), "?"), text(path)), [0] * 7)
                for j, v in enumerate((1, rb, wb, ou, ru, wu, cu)):
                    d[j] += v
    print(
        f"\n{'task':10} {'what':7} {'n':>3} {'read B':>8} {'write B':>8} {'open ms':>8} {'read':>6} {'write':>6} {'close':>6}  file"
    )
    for (task, op, path), d in sorted(by.items(), key=lambda kv: -sum(kv[1][3:])):
        print(
            f"{task:10} {op:7} {d[0]:3d} {d[1]:8d} {d[2]:8d} {d[3] / 1000:8.1f} {d[4] / 1000:6.1f} {d[5] / 1000:6.1f} {d[6] / 1000:6.1f}  {path}"
        )


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "tls":
        print(tls_table(Path(sys.argv[2]).read_text(errors="replace")))
    else:
        main()
