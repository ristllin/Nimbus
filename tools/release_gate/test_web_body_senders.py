"""Lane E2-OWN1 (B4): no web route sends a built body in one piece.

The pinned AsyncTCP (ESP32Async/AsyncTCP 9f03d11) answers 0 from AsyncClient::write when tcp_output fails after
tcp_write queued the bytes, and ESPAsyncWebServer's one-piece response (AsyncBasicResponse) then queues the same
window again: on the Freenove bench (15 Dec 2026) /api/models (56,872 B) arrived with a 5,744 B window twice and its
end lost while the internal heap refused 1,626 B allocations. AsyncTCP 3.6.x reports the queued bytes; this tree
stays pinned, so every body a route builds goes through nimbus::net::admission::bodyResponse or sendBody
(src/net/web_admission.cpp), which send anything over 4,096 B through a filler (add, then send). A literal body is
small and fixed: allowed.
"""

from __future__ import annotations

import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
NET = os.path.join(ROOT, "src", "net")
ONE_PIECE = re.compile(r"->(?:beginResponse|send)\(\s*[\w:]+\s*,\s*\"[^\"]*\"\s*,\s*(?![\s\"])([^;]+?)\);")


def one_piece_sends(text: str) -> "list[str]":
    return [m.group(0) for m in ONE_PIECE.finditer(text)]


def test_no_route_sends_a_built_body_in_one_piece():
    bad = []
    for name in sorted(os.listdir(NET)):
        if not name.endswith(".cpp") or name == "web_admission.cpp":
            continue
        with open(os.path.join(NET, name), encoding="utf-8") as f:
            bad += [f"{name}: {s}" for s in one_piece_sends(f.read())]
    assert not bad, "send these through admission::bodyResponse or sendBody:\n" + "\n".join(bad)


def test_the_check_sees_a_built_body_and_passes_a_literal():
    assert one_piece_sends('r->send(200, "application/json", out);')
    assert one_piece_sends('AsyncWebServerResponse* res = r->beginResponse(200, "application/json", s);')
    assert not one_piece_sends('r->send(400, "application/json", "{\\"error\\":\\"x\\"}");')
    assert not one_piece_sends('nimbus::net::admission::sendBody(r, 200, "application/json", out);')


def test_the_sender_takes_the_paced_stream_above_the_rule():
    """bodyResponse sends whole only what sentWhole allows, and streams the rest through cardStream (review web-2)."""
    with open(os.path.join(NET, "web_admission.cpp"), encoding="utf-8") as f:
        src = f.read()
    at = src.index("AsyncWebServerResponse* bodyResponse(")
    body = src[at : src.index("\nvoid sendBody(", at)]
    assert "nimbus::net::sentWhole(body.length())" in body
    assert "return cardStream(" in body
    assert "o.ready(held->length())" in body  # through the memory admission (busy or trickle)
