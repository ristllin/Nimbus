"""The bench's handshake profile (lane E2-LAT4): what it prints is read back right, and it is in no image but the bench's.

src/sys/lat_tls.cpp sees the library's calls through the linker's --wrap: a wrapper without its flag is never called (its
figure stays 0 and nobody notices), a flag without its wrapper does not link.
"""

import json
import re
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import lat_report  # noqa: E402

DIAL = {
    "host": "api.telegram.org",
    "at": 45280,
    "done": "whole",
    "name": 900,
    "tcp": 41000,
    "setup": 6000,
    "all": 610000,
    "parse": 8000,
    "certs": 4,
    "curve": "x25519",
    "make": 120000,
    "secret": 118000,
    "blocks": 9000,
    "small": 8800,
    "steps": {
        "client hello": [900, 0],
        "server hello": [700, 45000],
        "certificate": [98500, 12000],
        "key exchange": [15000, 100],
        "own key": [239000, 0],
        "server cipher": [300, 47000],
    },
    "sigs": [["chain", "RSA", 4096, 30000], ["chain", "RSA", 2048, 9000], ["key", "RSA", 2048, 9500]],
}


def line(**more) -> str:
    return "2026-12-22T23:00:00Z LAT TLS " + json.dumps({**DIAL, **more}, separators=(",", ":"))


def test_the_parts_add_up_to_the_dial():
    parts = dict(lat_report.tls_parts(DIAL))
    assert parts["all of it"] == 900 + 41000 + 6000 + 610000
    assert sum(v for k, v in parts.items() if k != "all of it") == parts["all of it"]
    assert parts["the chain's names and hashes and the roots' search"] == 98500 - 8000 - 39000
    assert parts["wait: server hello"] == 45000
    assert parts["our hello"] == 900
    assert min(parts.values()) >= 0


def test_the_board_prints_what_is_read():
    src = (ROOT / "src/sys/lat_tls.cpp").read_text()
    for key in DIAL:
        assert f'\\"{key}\\":' in src, key


def test_the_table_is_a_median_by_host_kind_and_curve():
    log = [line(all=600000 + 1000 * i, at=i) for i in range(5)]
    log += [log[0], line(curve="secp256r1", at=9), "LAT TLS on dials=6 first=x25519 inside=0", "tls: other 616 ms"]
    dials = lat_report.tls_dials("\n".join(log))
    assert {k: len(v) for k, v in dials.items()} == {
        ("api.telegram.org", "whole", "x25519"): 5,
        ("api.telegram.org", "whole", "secp256r1"): 1,
    }
    table = lat_report.tls_table("\n".join(log))
    assert "api.telegram.org, whole, x25519: median of 5" in table
    assert "649.9 (647.9, 651.9)  all of it" in table
    assert "chain signature 1: RSA 4096" in table


def rows(log: list) -> list:
    return [r.strip() for r in lat_report.tls_table("\n".join(log)).splitlines()]


def test_a_part_that_only_some_dials_have():
    """a wait that did not happen is 0; a signature of another chain says how many dials had it"""
    waits = {**DIAL["steps"], "certificate request": [10, 20000]}
    other = [["chain", "EC", 256, 90000], *DIAL["sigs"][1:]]
    t = rows([line(at=i) for i in range(9)] + [line(at=9, steps=waits, sigs=other)])
    assert "0.0 (0.0, 20.0)  wait: certificate request" in t
    assert "90.0 (90.0, 90.0)  chain signature 1: EC 256 (1 of 10)" in t
    assert "30.0 (30.0, 30.0)  chain signature 1: RSA 4096 (9 of 10)" in t
    assert "45.0 (45.0, 45.0)  wait: server hello" in t
    # each where a dial has it, the total last
    at = [next(i for i, r in enumerate(t) if what in r) for what in ("wait: server cipher", "our hello", "all of it")]
    late = next(i for i, r in enumerate(t) if "wait: certificate request" in r)
    assert at[0] < late < at[1] < at[2] == len(t) - 2


def test_a_dial_whose_beginning_was_not_seen_is_refused():
    """what the profile printed before the hello and the setup were wrapped: no host, a total since the start"""
    steps = {k: v for k, v in DIAL["steps"].items() if k != "client hello"}
    with pytest.raises(ValueError, match="no host"):
        lat_report.tls_table("\n".join([line(), line(host="", setup=0, all=95_641_900, steps=steps)]))


def flags(name: str) -> str:
    ini = (ROOT / "platformio.ini").read_text()
    m = re.search(rf"^{name} = (.*(?:\n[ \t]+.*)*)", ini, re.M)
    assert m, name
    return m[1]


def test_every_wrapper_has_its_flag_and_only_the_bench_has_them():
    src = (ROOT / "src/sys/lat_tls.cpp").read_text()
    wrapped = set(re.findall(r"^int __wrap_(\w+)\(", src, re.M))
    assert wrapped == set(re.findall(r"--wrap=(\w+)", flags("lat_tls_flags")))
    assert len(wrapped) == 10
    # the library writes its hello outside the client step: the dial's beginning is the end of its setup
    body = {w: src[src.index(f"int __wrap_{w}(") :].split("\n}\n")[0] for w in wrapped}
    for want in ("strlcpy(d->host", "s_begin = s_mark;", "d->setupUs = lap();"):
        assert want in body["mbedtls_ssl_setup"] and src.count(want) == 1, want
    assert "workUs[MBEDTLS_SSL_CLIENT_HELLO] +=" in body["mbedtls_ssl_write_client_hello"]
    assert "HELLO_REQUEST" not in body["mbedtls_ssl_handshake_client_step"]
    for w in wrapped:
        assert re.search(rf"= __real_{w}\(|return __real_{w}\(", src), f"{w} never calls the library"
    ini = (ROOT / "platformio.ini").read_text()
    users = [line for line in ini.splitlines() if "${s3.lat_trace_flags}" in line and not line.startswith(";")]
    assert users and all("-DNIMBUS_TEST " in u and "test-cyd" in u for u in users), users
    assert ini.count("${s3.lat_tls_flags}") == 1 and "${s3.lat_tls_flags}" in flags("lat_trace_flags")
    guard = "#if defined(NIMBUS_TEST) && defined(NIMBUS_LAT_TRACE)"
    assert src.index(guard) < src.index("#define MBEDTLS_ALLOW_PRIVATE")


def test_the_profile_changes_nothing_the_device_ships():
    """the one line in the dial seam is the bench's; the check of the server is never touched here"""
    seam = (ROOT / "src/sys/net_util.h").read_text()
    at = seam.index("nimbus::lat::dialBegins();")
    assert "#if defined(NIMBUS_TEST) && defined(NIMBUS_LAT_TRACE)" in seam[at - 80 : at]
    src = (ROOT / "src/sys/lat_tls.cpp").read_text()
    for never in ("conf_authmode", "conf_verify", "conf_ca_chain", "VERIFY_NONE", "setInsecure", "cert_profile"):
        assert never not in src, never
