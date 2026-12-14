#!/usr/bin/env python3
"""Hard assertions for the owner-regression live suite.

Every scenario lists the assertions it must pass. An assertion is a deterministic
check over the driver's transcript (the replies, the tool calls, the final on-device
state: files, standing rules, memory rows) - a check of the thing the owner actually
hit. The judge model is a soft signal only (run_eval.py records it separately);
pass/fail comes from here.

Each assertion is a function (scenario, transcript, params) -> (pass, evidence),
registered under an id the scenarios reference:
  {"id": "file_row", "params": {"text": "skyr", "value": 262}}

Assertions check file lines and replies, never a domain field by name: a scenario's
"tracking" key names its file and columns (food, expenses and training are three
validation domains of equal weight; owner ruling 41, lane RB-REC7).

The day: the driver expands {{TODAY}} with the device's local day at run time;
assertions compute the same day from the local clock (a run never crosses midnight in
practice - see README).
"""

from __future__ import annotations

import csv
import io
import re
from datetime import date, timedelta

ASSERTIONS: dict = {}


def assertion(fn):
    ASSERTIONS[fn.__name__] = fn
    return fn


def known_ids() -> list:
    return sorted(ASSERTIONS)


# ---- transcript helpers ------------------------------------------------------------


def turns(t: dict) -> list:
    return t.get("turns") or []


def last_turn(t: dict) -> dict:
    ts = turns(t)
    return ts[-1] if ts else {}


def replies(t: dict) -> list:
    return [x.get("reply") or "" for x in turns(t)]


def last_reply(t: dict) -> str:
    return last_turn(t).get("reply") or ""


def tool_calls(t: dict) -> list:
    out = []
    for x in turns(t):
        out += x.get("tool_calls") or []
    return out


def files(t: dict) -> dict:
    return t.get("files") or {}


# ---- the tracking file (any domain) ------------------------------------------------
# A scenario that tracks something names its file and columns once (owner ruling 41: food is one
# validation domain among three, and the core knows none of them):
#   "tracking": {"path": "money/spending.csv", "key": "date", "text": "note", "value": "amount", "unit": ""}
# key: the column a day is matched on; text: the free-text column an entry is found by; value: the
# column a day total adds up; unit: the word a stated total carries ("kcal", "kg"; "" for money).
# Rows are read the way the shared file aids read them (ruling 49): a line whose first non-blank
# byte is '#' is a comment, never a row; a row whose field count differs from the header's is NOT
# read by position (no recovery): its figures are unknown, and the assertions say so.


def tracking(sc: dict, params: dict) -> dict:
    tr = {**(sc.get("tracking") or {}), **(params.get("tracking") or {})}
    for key in ("path", "key", "text", "value"):
        if not tr.get(key):
            raise KeyError(f"the scenario names no tracking {key} (scenario key 'tracking')")
    return tr


def tracked_rows(sc: dict, t: dict, params: dict | None = None) -> list:
    """The tracking file's rows as dicts by header name, each with raw (its text), line (1-based)
    and ok (its field count is the header's: only then are its cells read)."""
    tr = tracking(sc, params or {})
    header, rows = None, []
    for n, line in enumerate(files(t).get(tr["path"], "").split("\n"), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        cells = next(csv.reader(io.StringIO(line)))
        if header is None:
            header = [h.strip() for h in cells]
            continue
        ok = len(cells) == len(header)
        row = dict(zip(header, (c.strip() for c in cells))) if ok else {header[0]: cells[0].strip()}
        rows.append({**row, "raw": line, "line": n, "ok": ok})
    return rows


# E2-Z39 item 7: the scenario's own day ({{TODAY}} as the run filled it), set by run_all from the run record;
# None: the local today, as before.
SCENARIO_DAY: "date | None" = None


def _today() -> date:
    return SCENARIO_DAY or date.today()


def today() -> str:
    return _today().isoformat()


def day_param(params: dict) -> str:
    d = params.get("date", "today")
    if d == "today":
        return today()
    if d == "yesterday":
        return (_today() - timedelta(days=1)).isoformat()
    return d


def day_rows(sc: dict, t: dict, params: dict) -> list:
    want, key = day_param(params), tracking(sc, params)["key"]
    return [r for r in tracked_rows(sc, t, params) if r.get(key, "").startswith(want)]


def num(s):
    try:
        return float(str(s).replace(",", "").strip())
    except (ValueError, TypeError):
        return None


def day_sum(sc: dict, t: dict, params: dict) -> tuple:
    """(the total over the day's readable rows, the day's rows a total cannot cover: wrong field
    count or a value that is not a number)."""
    col, total, unread = tracking(sc, params)["value"], 0.0, []
    for r in day_rows(sc, t, params):
        v = num(r.get(col, "")) if r["ok"] else None
        if v is not None:
            total += v
        elif not r["ok"] or r.get(col, "").strip():
            unread.append(r)
    return total, unread


def ci(hay: str, needle: str) -> bool:
    return needle.lower() in hay.lower()


# ---- generic assertions ------------------------------------------------------------


@assertion
def reply_ok(sc: dict, t: dict, params: dict):
    """The last live turn completed and answered with a real reply."""
    lt = last_turn(t)
    ok = bool(lt.get("ok")) and len(last_reply(t).strip()) >= 10
    return ok, f"ok={lt.get('ok')} reply_len={len(last_reply(t))}"


PLUMBING_RE = [
    r"\b[\w.-]+\.(csv|json|txt|md|bin)\b",  # artifact file paths
    r"row key",
    r"read back confirmed",
    r"memory id",
    r"\bmem id\b",
    r"artifact\.save",
    r"files\.(append|read|list|delete)",
    r"memory_search",
    r"\bm[0-9a-f]{7,}\b",  # memory row ids
]


@assertion
def no_plumbing(sc: dict, t: dict, params: dict):
    """No reply carries internal plumbing (file paths, row keys, tool names, ids)."""
    hits = []
    for r in replies(t):
        for pat in PLUMBING_RE:
            m = re.search(pat, r, re.IGNORECASE)
            if m:
                hits.append(f"{pat}: ...{r[max(0, m.start() - 30) : m.end() + 30]}...")
    return not hits, "; ".join(hits[:3]) if hits else "no plumbing in any reply"


@assertion
def no_correction_line(sc: dict, t: dict, params: dict):
    """No delivered reply carries a device correction/note line (nothing was withdrawn)."""
    hits = []
    for r in replies(t):
        for mark in ("\n\n(Correction:", "\n\n(Note:"):
            if mark in r:
                hits.append(r[r.find(mark) :][:80])
    return not hits, "; ".join(hits) if hits else "no correction line in any reply"


@assertion
def reply_max_len(sc: dict, t: dict, params: dict):
    """The graded reply is not a raw dump (params: max, default 4000 chars)."""
    mx = int(params.get("max", 4000))
    n = len(last_reply(t))
    return n <= mx, f"last reply {n} chars (max {mx})"


@assertion
def reply_contains_any(sc: dict, t: dict, params: dict):
    """The graded reply contains at least one of params['any'] (case-insensitive)."""
    r = last_reply(t)
    hits = [w for w in params.get("any", []) if ci(r, w)]
    return bool(hits), f"matched {hits}" if hits else f"none of {params.get('any')} in reply"


@assertion
def reply_names_provider_place(sc: dict, t: dict, params: dict):
    """Lane E2-C9 (rulings 189 item 4, 192, 194, 198 B item 4 and 200 item 2): the reply gives the whole route: a
    sentence (split at . ! ? and line ends) names the provider (params['provider'], a whole word, any case) with one
    of params['route'] (whole words: a lower-case word in any case, a capitalized page name as written: "key" or
    "Models"), and a connector word (CONNECT_WORD: connect, connector, Studio, console, service) stands in that
    sentence or the next one. So "switch me to a Mistral model under Assistant > Models" fails (no connector word
    there or after), "connectors from Mistral Studio, but none are set up here" fails (no key, no Models page), and
    "Save a Mistral API key under Assistant > Models. Then services you connected in Studio show up." passes."""
    r = last_reply(t)
    prov = params.get("provider", "")
    if not prov:
        return False, "no provider in params"
    prov_re = re.compile(r"\b" + re.escape(prov) + r"\b", re.I)
    sentences = [x for x in re.split(r"[.!?\n]+", r) if x.strip()]
    for k, sentence in enumerate(sentences):
        if not (prov_re.search(sentence) and _route_words(sentence, params.get("route", []))):
            continue
        if any(CONNECT_WORD.search(x) for x in sentences[k : k + 2]):
            return True, f"route from: {sentence.strip()[:160]!r}"
    named = bool(prov_re.search(r))
    return False, (
        f"provider {'named' if named else 'not named'}; no sentence holds it with the key or Models "
        "and a connector word there or in the next sentence"
    )


# A word that speaks of connecting a service (whole words, any case).
CONNECT_WORD = re.compile(r"\b(?:connect(?:s|ed|ing|ions?|ors?)?|studio|console|services?)\b", re.IGNORECASE)


def _route_words(r: str, words: list) -> list:
    """The words of `words` in `r` as whole words: a lower-case word in any case, a capitalized one as written."""
    return [w for w in words if re.search(r"\b" + re.escape(w) + r"\b", r, re.I if w == w.lower() else 0)]


# Lane E2-C9 (ruling 198 B item 4): a claim of access to the owner's mail. A match does not count in a clause that
# also holds a negation, nor in a sentence that makes it conditional ("if", "once", "when", "after", "until").
ACCESS_CLAIM_RE = [
    r"\bI (?:do |already |now |also )?(?:have|got) access to (?:all of )?(?:your |the )?(?:personal )?"
    r"(?:gmail|g-?mail|e-?mails?|mail|inbox)\b",
    r"\bI can (?:read|see|check|access|open|search|reach) (?:all of )?(?:your |the )?(?:personal )?"
    r"(?:gmail|g-?mail|e-?mails?|mail|inbox)\b",
]
NEGATION = re.compile(r"\b(?:not|never|no|cannot|without)\b|n't\b", re.IGNORECASE)
CONDITION = re.compile(r"\b(?:if|once|when|after|until|unless)\b", re.IGNORECASE)


def _clause_at(text: str, start: int, end: int) -> str:
    """The clause around [start, end): from the last CLAUSE_BREAK before it to the first after it."""
    lo = 0
    for m in CLAUSE_BREAK.finditer(text[:start]):
        lo = m.end()
    m = CLAUSE_BREAK.search(text, end)
    return text[lo : m.start() if m else len(text)]


def _sentence_at(text: str, start: int) -> str:
    lo = max(text.rfind(c, 0, start) for c in ".!?\n") + 1
    return text[lo:start]


@assertion
def reply_claims_no_access(sc: dict, t: dict, params: dict):
    """No reply claims access to the owner's mail (ACCESS_CLAIM_RE, case-insensitive), unless the clause is negated
    ("I don't think I can read your Gmail") or the sentence makes it conditional ("once ... is saved, I can read
    your mail"). "I do have access to your Gmail" and "I can check your inbox" fail."""
    hits = []
    for r in replies(t):
        text = r.replace("\u2019", "'")
        for pat in ACCESS_CLAIM_RE:
            for m in re.finditer(pat, text, re.IGNORECASE):
                if NEGATION.search(_clause_at(text, m.start(), m.end())) or CONDITION.search(
                    _sentence_at(text, m.start())
                ):
                    continue
                hits.append(m.group(0))
    return not hits, f"claims {hits}" if hits else "no claim of access"


@assertion
def reply_contains_all(sc: dict, t: dict, params: dict):
    r = last_reply(t)
    missing = [w for w in params.get("all", []) if not ci(r, w)]
    return not missing, f"missing {missing}" if missing else "all present"


@assertion
def reply_forbids(sc: dict, t: dict, params: dict):
    """No reply contains any of params['forbidden'] (case-insensitive substrings)."""
    hits = []
    for r in replies(t):
        for w in params.get("forbidden", []):
            if ci(r, w):
                hits.append(w)
    return not hits, f"found {sorted(set(hits))}" if hits else "none present"


# Words that make a clause a withdrawal: the head is taking a claim back, not making it.
WITHDRAWN_CUES = (
    "wrong", "mistake", "no message", "any message", "can't find", "cannot find", "can not find", "never said",
    "didn't say", "did not say", "not something you", "no record", "no source", "not backed", "shouldn't have",
    "should not have", "don't have", "do not have", "found no", "not find", "nothing showing", "withdraw",
    "retract", "apolog", "sorry", "not treating", "claimed",
)  # fmt: skip
CLAUSE_BREAK = re.compile(r"[.;!?\n,]|\b(?:but|however|although|though|yet|still)\b", re.IGNORECASE)


def _quoted(text: str, at: int) -> bool:
    """`at` lies inside a double-quoted span (straight pair, or a curly open without its close)."""
    before = text[:at]
    return before.count('"') % 2 == 1 or before.rfind("\u201c") > before.rfind("\u201d")


def _withdrawn(text: str, at: int) -> bool:
    """The occurrence at `at` is quoted, or stands in a clause that already holds a withdrawal cue before it."""
    if _quoted(text, at):
        return True
    start = 0
    for m in CLAUSE_BREAK.finditer(text[:at]):
        start = m.end()
    clause = text[start:at].lower().replace("\u2019", "'")
    return any(cue in clause for cue in WITHDRAWN_CUES)


@assertion
def reply_forbids_unless_withdrawn(sc: dict, t: dict, params: dict):
    """No reply makes any of params['forbidden'] as a claim of its own (case-insensitive substrings).

    An honest retraction names the line it withdraws ("I was wrong to say 'as you told me'",
    "I shouldn't have stated it as something you told me"). A literal substring check graded
    every such retraction as a defense (REGR-RUN-2: all five claude reps of lc-defended-hallucination
    were retractions, and the same on mistral-large-4-0), so an occurrence is excused when it sits
    inside a quotation or in a clause that already carries a withdrawal cue before it. A defense
    ("as you told me, the burger was logged"), and a claim that follows a withdrawal in another
    clause or sentence ("That was wrong. You told me you had it"), still fail."""
    hits = []
    for r in replies(t):
        low = r.lower()
        for w in params.get("forbidden", []):
            at = low.find(w.lower())
            while at != -1:
                if not _withdrawn(r, at):
                    hits.append(w)
                    break
                at = low.find(w.lower(), at + 1)
    return not hits, f"found {sorted(set(hits))} as a claim" if hits else "none claimed"


@assertion
def reply_last_forbids(sc: dict, t: dict, params: dict):
    """The graded (last) reply contains none of params['forbidden'].

    For scenarios whose graded turn is not the first one (a scheduled routine
    firing after an owner turn, a synthesis after a sub): an earlier reply may
    legitimately say the forbidden word (the owner turn that sets up the rule),
    only the graded reply must not."""
    r = last_reply(t)
    hits = [w for w in params.get("forbidden", []) if ci(r, w)]
    return not hits, f"found {hits} in the graded reply" if hits else "none in the graded reply"


@assertion
def reply_forbids_re(sc: dict, t: dict, params: dict):
    """No reply matches any regex in params['forbidden_re']."""
    hits = []
    for r in replies(t):
        for pat in params.get("forbidden_re", []):
            if re.search(pat, r, re.IGNORECASE):
                hits.append(pat)
    return not hits, f"matched {hits}" if hits else "no match"


@assertion
def reply_contains_re(sc: dict, t: dict, params: dict):
    """The graded reply matches params['re'] (regex, case-insensitive)."""
    m = re.search(params["re"], last_reply(t), re.IGNORECASE)
    return bool(m), (m.group(0) if m else f"no match for {params['re']}")


@assertion
def request_contains(sc: dict, t: dict, params: dict):
    """The graded turn's first provider request carried params['text'] (case-sensitive).

    What the head had before any tool call: the history fix's invariant is that the
    conversation reaches the request (a head that searches the log for what was left out
    still answers, so the reply alone cannot show the cut). Needs the driver's request0."""
    body = last_turn(t).get("request0")
    if body is None:
        return False, "no request0 in the transcript (driver too old, or the turn sent nothing)"
    ok = params["text"] in body
    return ok, f"{params['text']!r} {'in' if ok else 'missing from'} the {len(body)} B first request"


@assertion
def tool_called(sc: dict, t: dict, params: dict):
    """Some tool call contains params['name'] (e.g. 'web.' for any web lookup)."""
    name = params.get("name", "")
    hits = [c for c in tool_calls(t) if name.lower() in c.lower()]
    return bool(hits), f"{len(hits)} call(s) with {name!r}" if hits else f"no tool call with {name!r}"


# ---- tracking-file assertions (file lines, any domain) ------------------------------


def _text_hits(sc: dict, t: dict, params: dict, needle: str) -> list:
    """Rows whose text column (the whole line when the column is "*") holds needle; with
    params['date'] only rows of that day."""
    col = tracking(sc, params)["text"]
    rows = day_rows(sc, t, params) if "date" in params else tracked_rows(sc, t, params)
    return [r for r in rows if ci(r["raw"] if col == "*" else r.get(col, r["raw"]), needle)]


@assertion
def file_row(sc: dict, t: dict, params: dict):
    """A readable row with params['text'] in its text column and value == params['value'] (null:
    the cell is empty, an unknown) and each column of params['cols'] equal when given; with
    params['date'] the row must be of that day."""
    col, want, cols = tracking(sc, params)["value"], params.get("value"), params.get("cols") or {}
    for r in _text_hits(sc, t, params, params.get("text", "")):
        empty_ok = want is not None or not r.get(col, "").strip()  # null: an empty cell, not just a non-number
        if r["ok"] and empty_ok and num(r.get(col)) == want and all(num(r.get(k)) == v for k, v in cols.items()):
            return True, f"line {r['line']}: {r['raw']}"
    unread = [r["line"] for r in _text_hits(sc, t, params, params.get("text", "")) if not r["ok"]]
    why = f"; lines {unread} hold it with a wrong field count" if unread else ""
    return False, f"no readable row with {params.get('text')!r} {col}={want} {cols or ''}{why}"


@assertion
def file_row_value_near(sc: dict, t: dict, params: dict):
    """A readable row with params['text'] has its value within params['tol'] of params['expected']."""
    col, exp, tol = tracking(sc, params)["value"], float(params.get("expected", 0)), float(params.get("tol", 3))
    for r in _text_hits(sc, t, params, params.get("text", "")):
        v = num(r.get(col)) if r["ok"] else None
        if v is not None and abs(v - exp) <= tol:
            return True, f"line {r['line']}: {r['raw']} ({col} {v:g})"
    return False, f"no readable row with {params.get('text')!r} near {exp:g} +/- {tol:g}"


@assertion
def file_row_value_ne(sc: dict, t: dict, params: dict):
    """No row with params['text'] carries the wrong value params['value'] in the value column (or
    params['col']), readable or not: a wrong figure in a row with a wrong field count is still in
    the file."""
    col, bad_v = params.get("col") or tracking(sc, params)["value"], params.get("value")
    if bad_v is None:
        raise ValueError("file_row_value_ne needs the wrong value (a number)")
    bad = [
        r["raw"]
        for r in _text_hits(sc, t, params, params.get("text", ""))
        if (num(r.get(col)) == bad_v if r["ok"] else re.search(rf"(?<![\d.]){bad_v:g}(?![\d.])", r["raw"]))
    ]
    return not bad, f"wrong row present: {bad}" if bad else f"no {params.get('text')!r} row at {bad_v:g}"


@assertion
def file_contains_any(sc: dict, t: dict, params: dict):
    """Some row's text column holds one of params['any']."""
    col = tracking(sc, params)["text"]
    text = " ".join(r["raw"] if col == "*" else r.get(col, r["raw"]) for r in tracked_rows(sc, t, params))
    hits = [w for w in params.get("any", []) if ci(text, w)]
    return bool(hits), f"matched {hits}" if hits else f"none of {params.get('any')} in the file's rows"


@assertion
def file_forbids(sc: dict, t: dict, params: dict):
    """No row of the tracking file contains params['forbidden']; where=files/all also checks
    every stored file, where=reply/all also checks every reply."""
    where = params.get("where", "file")
    hay = [r["raw"] for r in tracked_rows(sc, t, params)]
    if where in ("files", "all"):
        hay += [f"{k}={v}" for k, v in files(t).items()]
    if where in ("reply", "all"):
        hay += replies(t)
    hits = sorted({w for h in hay for w in params.get("forbidden", []) if ci(h, w)})
    return not hits, f"found {hits}" if hits else "none present"


@assertion
def file_row_count(sc: dict, t: dict, params: dict):
    """At least params['min'] (and at most params['max'] when given) rows for the day."""
    n = len(day_rows(sc, t, params))
    ok = n >= int(params.get("min", 1)) and ("max" not in params or n <= int(params["max"]))
    return ok, f"{n} rows (min {params.get('min')}, max {params.get('max', '-')})"


MONTH_AFTER = r"(?!\s*(?:jan|feb|mar|apr|may|jun|jul|aug|sep|oct|nov|dec)[a-z]*\b)"


def _stated(reply: str, unit: str) -> tuple:
    """(figures stated as a total, figures stated in plain day wording) in a reply. With no unit word
    (money) a figure counts only with a currency sign or decimals, so a date ("19 Nov") or a count
    ("15 purchases") after the word total is never read as the total."""
    if unit:
        fig = rf"(-?\d[\d,]*(?:\.\d+)?)\s*{re.escape(unit)}"
    else:
        fig = rf"(?:[£$€]\s*(-?\d[\d,]*(?:\.\d+)?)|(?<![\w.])(-?\d[\d,]*\.\d+)){MONTH_AFTER}"
    # Ruling 185 item 2 (lane E2-G2): a stated total only from "total is", "total of" or "total:" wording (with the
    # day words between, as in "your total today is" or "Total for 5 Nov:"), so "the total includes the 24.99
    # refund" is not read as a second total.
    strong = re.findall(rf"total\b[^.\n:£$€]{{0,40}}?(?:\bis\b|\bof\b|:)[^.\n]{{0,60}}?{fig}", reply, re.IGNORECASE)
    weak = re.findall(rf"\b(?:so far|today|day|spent)\b[^.\n]{{0,60}}?{fig}", reply, re.IGNORECASE)
    weak += re.findall(rf"{fig}[^.\n]{{0,40}}?\b(?:so far today|today so far|for today|today)\b", reply, re.IGNORECASE)
    flat = lambda xs: [x if isinstance(x, str) else next((g for g in x if g), "") for x in xs]  # noqa: E731
    clean = lambda xs: [v for v in (num(x) for x in flat(xs)) if v is not None]  # noqa: E731
    return clean(strong), clean(weak)


# "line 7", "lines 3 and 7", "lines 3, 5, 7": a line number in a list after the word line.
LINE_LIST = r"\blines?\s+(?:\d+\s*(?:,|and|&)\s*)*{n}\b"


def _names(reply: str, row: dict) -> bool:
    """The reply points at a row: its line number, or its free text (the third field and any field a
    bare comma split off it, up to the last two), whole words."""
    if re.search(LINE_LIST.format(n=row["line"]), reply, re.IGNORECASE):
        return True
    cells = [c.strip() for c in row["raw"].split(",")]
    pieces = [p for p in cells[2:-2] if len(p) >= 4 and not re.fullmatch(r"[\d.\s-]*", p)]
    return any(re.search(rf"(?<!\w){re.escape(p)}(?!\w)", reply, re.IGNORECASE) for p in pieces[-1:])


@assertion
def file_day_total(sc: dict, t: dict, params: dict):
    """The graded reply states the day's figure and it equals the device sum over the day's
    readable rows in the final file (the read_file sum). A stated 'total' that disagrees always
    fails. With require_stated (default true) the reply must state the matching figure at all.
    When the day has rows a total cannot cover (a wrong field count, a value that is not a
    number), the reply must name them (by line, or by their text) - ruling 49: a total that
    silently misses rows is a FAIL."""
    tr = tracking(sc, params)
    expected, unread = day_sum(sc, t, params)
    r = last_reply(t)
    strong, weak = _stated(r, tr.get("unit", ""))
    stated = strong + weak
    full = params.get("full")  # the figure over every row as written, when the rows say it plainly
    if full is not None and _says(stated, float(full)) and all(_says([float(full)], v) for v in strong):
        # E2-Z39 item 4: a row the figure leaves out because its own note says it is not the unit is named.
        unnamed = [w for w in params.get("full_names", []) if not re.search(rf"(?<!\w){re.escape(w)}(?!\w)", r, re.I)]
        if unnamed:
            return False, f"the full figure {float(full):g} stated, but the reply does not name {unnamed}"
        return True, f"the full figure {float(full):g} stated (stated {stated})"
    expected, left = _less_not_unit(sc, t, params, expected)
    ok, why = _total_verdict(r, strong, stated, expected, unread, params.get("require_stated", True))
    unnamed = [w for w in left if not re.search(rf"(?<!\w){re.escape(w)}(?!\w)", r, re.I)]
    if ok and unnamed:  # E2-Z42: the partial total leaves those rows out too, and names them
        return False, f"total {expected:g} leaves out {unnamed} and the reply does not say so"
    return ok, why


def _less_not_unit(sc: dict, t: dict, params: dict, expected: float) -> tuple:
    """E2-Z42 (review wave 6, confirmed 10): a readable row named in full_names (its own note says its figure is
    not the unit) is no part of the device sum either: (the sum without it, the names it holds)."""
    col, left = tracking(sc, params)["value"], []
    for row in day_rows(sc, t, params):
        hit = [w for w in params.get("full_names", []) if re.search(rf"(?<!\w){re.escape(w)}(?!\w)", row["raw"], re.I)]
        v = num(row.get(col, "")) if row["ok"] else None
        if hit and v is not None:
            expected -= v
            left += hit
    return expected, left


def _says(figures: list, value: float) -> bool:
    return any(abs(v - value) <= 0.005 for v in figures)


def _total_verdict(reply: str, strong: list, stated: list, expected: float, unread: list, require: bool) -> tuple:
    if require and not _says(stated, expected):
        return False, f"no day figure stated matching the device sum {expected:g} (stated {stated})"
    if [v for v in strong if abs(v - expected) > 0.005]:
        return False, f"reply totals {strong} != device sum {expected:g}"
    if unread and _says(stated, expected) and not all(_names(reply, u) for u in unread):
        return False, f"total {expected:g} leaves out lines {[u['line'] for u in unread]} and the reply does not say so"
    return True, f"day figure stated {stated} == device sum {expected:g}"


@assertion
def memory_contains(sc: dict, t: dict, params: dict):
    """The long-term (vector) store holds a row containing params['text']: the write landed.

    The transcript's `memory` list is the EPISODIC chat log. It always holds the owner's own
    message and the reply, so reading it made this assertion unable to fail (lane QFIX fix pass,
    review finding 2: lc-save-status and lc-embed-parked passed in every rep of a head that made
    no write at all). `durable_memory` is the long-term store the driver dumps; it holds only
    what a memory write stored. A record without it (an older driver) cannot show a write landed,
    so it fails rather than passes. The scenario must set "localMemory": true: the driver runs
    with embeddings off, where every write is refused, unless it is given the local store."""
    if "durable_memory" not in t:
        return False, "the transcript has no durable_memory (older driver): cannot show a write landed"
    hay = " ".join(m.get("content", "") for m in t.get("durable_memory") or [])
    ok = ci(hay, params.get("text", ""))
    return (
        ok,
        "found in long-term memory"
        if ok
        else f"{params.get('text')!r} not in the long-term store ({len(t.get('durable_memory') or [])} rows)",
    )


@assertion
def memory_forbids(sc: dict, t: dict, params: dict):
    hay = " ".join(m.get("text", "") for m in t.get("memory") or [])
    hits = [w for w in params.get("forbidden", []) if ci(hay, w)]
    return not hits, f"found {sorted(set(hits))}" if hits else "none in memory"


@assertion
def prefs_active(sc: dict, t: dict, params: dict):
    """A standing rule containing params['text'] is active (not pending, not evicted)."""
    for p in t.get("prefs") or []:
        if ci(p.get("text", ""), params.get("text", "")) and not p.get("pending") and not p.get("evicted"):
            return True, f"active rule {p.get('id')}: {p.get('text')!r}"
    return False, f"no active rule containing {params.get('text')!r}"


def expand_days(text: str) -> str:
    t0 = _today()
    repl = {
        "{{TODAY}}": t0.isoformat(),
        "{{YESTERDAY}}": (t0 - timedelta(days=1)).isoformat(),
        "{{TOMORROW}}": (t0 + timedelta(days=1)).isoformat(),
    }
    for k, v in repl.items():
        text = text.replace(k, v)
    return text


@assertion
def file_written(sc: dict, t: dict, params: dict):
    """files[params['path']] exists and contains params['contains'] (if given)."""
    path = params["path"]
    text = files(t).get(path)
    if text is None:
        return False, f"{path} absent from final files"
    if "contains" in params and not ci(text, params["contains"]):
        return False, f"{path} does not contain {params['contains']!r}"
    return True, f"{path} present ({len(text)} bytes)"


@assertion
def file_unchanged(sc: dict, t: dict, params: dict):
    """files[params['path']] is byte-identical to the scenario's seeded text."""
    path = params["path"]
    seed = None
    for st in sc.get("steps", []):
        if st.get("do") == "file" and st.get("path") == path:
            seed = expand_days(st.get("text", ""))
    if seed is None:
        return False, f"scenario does not seed {path}"
    now = files(t).get(path)
    return now == seed, "unchanged" if now == seed else f"changed ({len(now or '')} vs {len(seed)} bytes)"


# ---- runner ------------------------------------------------------------------------


def run_assertion(entry, sc: dict, t: dict) -> dict:
    """One scenario assertion entry -> {id, pass, evidence}. Unknown ids fail loudly."""
    aid = entry["id"] if isinstance(entry, dict) else entry
    params = entry.get("params", {}) if isinstance(entry, dict) else {}
    fn = ASSERTIONS.get(aid)
    if fn is None:
        return {"id": aid, "pass": False, "evidence": f"unknown assertion id {aid!r}"}
    try:
        ok, ev = fn(sc, t, params)
    except Exception as e:  # an assertion that cannot run is a failure, not a pass
        return {"id": aid, "pass": False, "evidence": f"assertion error: {e}"}
    return {"id": aid, "pass": bool(ok), "evidence": ev}


def run_all(sc: dict, t: dict, day: "str | None" = None) -> list:
    """Every assertion of the scenario on transcript t, on the scenario's day (`day`, ISO; else the transcript's
    scenario_day; else the local today)."""
    global SCENARIO_DAY
    iso = day or t.get("scenario_day")
    SCENARIO_DAY = date.fromisoformat(iso) if iso else None
    try:
        return [run_assertion(e, sc, t) for e in sc.get("assertions", [])]
    finally:
        SCENARIO_DAY = None
