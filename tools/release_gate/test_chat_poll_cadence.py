"""The web page asks for a chat reply every half second, and not longer than it did (item 29, lane E2-TLS1).

The page's own _chatPump and _chatGap, cut out of the assembled page, run under node with a clock and a device that
answers at a set time. Before, the page asked every 1.5 s, so a reply stood on the device for up to 1.5 s.
"""

from __future__ import annotations

import json
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import webui_concat_check  # noqa: E402

RIG = r"""
const [protocol, answerAt, lostFrom, lostTo, doneAt] = JSON.parse(process.argv[1]);
let now = 0, queue = [], asks = 0, askedAt = [], lostAsks = 0, pend = {_tx: {}, style: {}, remove() { pend.removed = now; }};
const location = {protocol}, $ = () => ({}), document = {createElement: () => ({style: {}})};
Date.now = () => now;
const setTimeout = (f, ms) => { queue.push([now + ms, queue.length, f]); };
let shown = null;
const _mdInto = () => { shown = now; }, _provLabel = x => x, _chatWatch = () => {}, loadChatHistory = () => {}, _chatSendFail = e => 'send ' + e;
const headNow = () => 'cumulo', _chatPic = () => {};  // an AI service is there, no picture came with the reply
class URLSearchParams {}
const fetch = (url, opt) => {
  if (opt) return Promise.resolve({ok: true, json: () => Promise.resolve({turn: 7})});
  ++asks; askedAt.push(now);
  if (now >= lostFrom && now < lostTo) { ++lostAsks; return Promise.reject(new Error('no answer')); }
  const d = now >= answerAt ? {reply: 'hi'} : {pending: now < doneAt};
  return Promise.resolve({json: () => Promise.resolve(d)});
};
const settle = () => new Promise(r => setImmediate(r));
(async () => {
  _chatQ.push({text: 'hello', pend});
  _chatPump();
  for (let i = 0; i < 5; ++i) await settle();
  while (queue.length && shown === null && !pend.textContent) {
    queue.sort((a, b) => a[0] - b[0] || a[1] - b[1]);
    const [at, , f] = queue.shift();
    now = Math.max(now, at);
    f();
    for (let i = 0; i < 5; ++i) await settle();
  }
  process.stdout.write(JSON.stringify({shown, asks, askedAt, lostAsks, ended: now, says: pend.textContent || ''}));
})();
"""


def _function(src: str, name: str) -> str:
    start = src.index(f"function {name}(")
    depth = 0
    for i in range(src.index("{", start), len(src)):
        depth += {"{": 1, "}": -1}.get(src[i], 0)
        if depth == 0:
            return src[start : i + 1]
    raise AssertionError(f"{name}: no end")


def _run(protocol="http:", answer_at=10**9, lost=(0, 0), done_at=10**9) -> dict:
    node = shutil.which("node")
    if not node:
        pytest.skip("node is not installed")
    page = webui_concat_check.fragment_payload(ROOT / "include/web/ui_js.h")
    code = "let _chatQ=[],_chatBusy=false,_chatAtt=[],_chatHeld=null;" + "".join(
        _function(page, f) + "\n" for f in ("_chatIdle", "_chatGap", "_chatPump")
    )
    args = json.dumps([protocol, answer_at, lost[0], lost[1], done_at])
    out = subprocess.run([node, "-e", code + RIG, args], capture_output=True, text=True, timeout=60, check=True)
    return json.loads(out.stdout)


def test_a_reply_is_on_the_page_within_half_a_second():
    waits = []
    for at in range(2000, 6000, 137):
        r = _run(answer_at=at)
        waits.append(r["shown"] - at)
    assert max(waits) <= 500, waits
    assert sum(waits) / len(waits) < 300  # 750 before


def test_a_long_turn_is_asked_for_no_more_often_than_before():
    r = _run(answer_at=300_000)
    late = [b - a for a, b in zip(r["askedAt"], r["askedAt"][1:]) if a >= 30_000]
    assert set(late) == {1500}
    assert r["asks"] <= 300_000 / 1500 + 41  # forty more questions in all, in the first half minute
    assert r["shown"] - 300_000 <= 1500


def test_through_the_cloud_nothing_changes():
    r = _run(protocol="https:", answer_at=20_000)
    assert set(b - a for a, b in zip(r["askedAt"], r["askedAt"][1:])) == {1500}


def test_it_gives_up_when_it_did():
    r = _run()  # pending for ever
    assert "taking longer than usual" in r["says"] and 780_000 <= r["ended"] <= 790_000
    r = _run(done_at=0)  # never pending, no reply: a race the page rides out for a minute
    assert "taking longer than usual" in r["says"] and 60_000 <= r["ended"] <= 63_000


def test_one_lost_question_is_not_the_end():
    r = _run(answer_at=5000, lost=(2000, 2400))
    assert r["lostAsks"] == 1 and r["shown"] is not None and r["shown"] <= 6500
    r = _run(answer_at=60_000, lost=(2000, 10**9))
    assert r["lostAsks"] == 3 and "Lost contact" in r["says"]
