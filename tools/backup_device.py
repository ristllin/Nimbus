#!/usr/bin/env python3
"""backup_device.py - pull a Nimbus device's user data to the Mac.

The owner dogfoods a device; its SD card is a single point of failure (cold
joints have unmounted cards before). This pulls everything user-valuable over
the token-gated HTTP API into a dated folder:

  <dest>/<devName>/<YYYY-MM-DD_HHMM>/
    files/<project>/<name>       every artifact-store file, byte-for-byte, and the saved
                                 Telegram media, only as the rows the paged listing names
                                 (telegram-<chat>/<day>/<file>, through /api/files/dl): no
                                 other route (no day ZIP, no index records); a row the
                                 listing skips or doubles (its stated limit) is so here too.
                                 Firmware before v5.2.1 lists only its newest 50 saved
                                 Telegram media: the rest are not in such a backup, and
                                 MANIFEST.json "warnings" says so
    vectors.json                 the full vector DB (content + metadata, paged)
    episodic.jsonl               the full episodic history (day-streams, paged)
    scratchpad.json              goal tiers
    state.json                   /api/state snapshot (fw, storage, health)
    usage.json                   the usage/budget ledger view
    MANIFEST.json                what was saved, sizes, and any per-item errors

Auth: the per-device access token travels as the "X-Nimbus-Token" header on
every request. A URL query (?t=) is dropped by the device since CUM-45 (a query
lands in browser/history/log records), so it is never used here.

Secrets (provider keys, tokens) are deliberately NOT exported - NVS config is
not user data and a backup folder must not become a credential store.

Usage:
  python3 tools/backup_device.py --ip 192.0.2.10 --token <ACCESS_TOKEN> \
      [--dest ~/NimbusBackups]

Read-only: only GETs (and the paged vector/episodic browse). Safe to run any time.
"""

import argparse
import datetime
import json
import pathlib
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


def get(base, tok, path, params=None, timeout=30):
    url = base + path
    if params:
        url += "?" + urllib.parse.urlencode(params)
    # CUM-45: the token authenticates on the X-Nimbus-Token header, NEVER a ?t=
    # query param (the device drops the query). One header, every request.
    req = urllib.request.Request(url, headers={"X-Nimbus-Token": tok})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


class ListingUnfinished(Exception):
    pass


def _listing_page(base, tok, params, wait, tries=10):
    """One listing request; a 503 (busy) is waited out (Retry-After, else 1 s) and asked again, at most `tries`."""
    for _ in range(tries):
        try:
            return json.loads(get(base, tok, "/api/files/list", params))
        except urllib.error.HTTPError as e:
            if e.code != 503:
                raise
            wait(float(e.headers.get("Retry-After") or 1))
    raise ListingUnfinished(f"busy {tries} times at {params}")


def _follow_archive(base, tok, arc, files, wait, seen):
    """The archive's pages from the state `arc` until "done": why it stopped short, or "". `seen["unread"]` is set
    as soon as a page says it passed an unreadable folder, so an exception after it still reaches the manifest."""
    busy = 0
    seen["unread"] = seen.get("unread") or bool(arc and arc.get("unread"))
    while arc and arc.get("state") in ("more", "busy"):
        busy = busy + 1 if arc["state"] == "busy" else 0
        if busy > 10:
            return f"busy at {arc.get('cursor')}"
        if busy:
            wait(1)
        page = _listing_page(base, tok, {"arc": arc.get("cursor", "")}, wait)
        files.extend(page.get("files", []))
        nxt = page.get("archive") or {"state": "done"}
        seen["unread"] = seen["unread"] or bool(nxt.get("unread"))
        if nxt.get("state") == "more" and nxt.get("cursor") == arc.get("cursor"):
            return f"the cursor did not move at {arc.get('cursor')}"
        arc = nxt
    if arc and arc.get("state") != "done":
        return f"{arc.get('state')} at {arc.get('cursor')}"
    return ""


def list_all_files(base, tok, manifest, wait=time.sleep):
    """Every file the listing names. The store pages by offset while "more"; then the Telegram archive's media,
    one bounded page per cursor until its state is "done" (lane E2-Z78): a "busy" page is asked again after a
    short wait (at most 10 times in a row); an "error", a cursor that does not move, a listing that cannot be
    finished and a page that passed an unreadable folder ("unread") are said in the manifest, naming the phase, and
    what was listed is returned. A device released before the paged listing (before v5.2.1) sends no "archive"
    field: its archive rows ride the first page and are only its newest 50 saved Telegram media, so the rest are
    not in the backup; manifest["warnings"] says so."""
    files, seen, arc = [], {}, None
    try:
        page = _listing_page(base, tok, {"limit": 1000, "offset": 0}, wait)
        files, arc = list(page.get("files", [])), page.get("archive")
        if arc is None and any(f.get("readOnly") for f in files):
            manifest.setdefault("warnings", []).append(
                "this device's firmware lists only its newest 50 saved Telegram media; the rest are not in this backup"
            )
        while page.get("more") and page.get("nextOffset"):
            page = _listing_page(base, tok, {"limit": 1000, "offset": page["nextOffset"]}, wait)
            files.extend(f for f in page.get("files", []) if not f.get("readOnly"))
    except Exception as e:  # noqa: BLE001 - the manifest says it; the backup goes on with what was listed
        manifest["errors"].append(
            f"artifact store not listed to the end: {type(e).__name__}: {e}; the saved Telegram media were not followed"
        )
        return files
    try:
        why = _follow_archive(base, tok, arc, files, wait, seen)
    except Exception as e:  # noqa: BLE001
        why = f"{type(e).__name__}: {e}"
    if seen.get("unread"):
        manifest["errors"].append("saved Telegram media: the device passed a folder it could not read (unread)")
    if why:
        manifest["errors"].append(f"saved Telegram media not listed to the end: {why}")
    return files


def export_episodic(base, tok, root, manifest):
    """Page the full episodic history to episodic.jsonl (one message per line).

    Walks GET /api/mem/episodic with cold=1 (reads the SD day-streams below the
    boot-scan index, not just the in-RAM window), following the nextBefore cursor
    the store hands back until no older history remains. Writes incrementally so a
    mid-run failure still leaves what was pulled on disk.
    """
    count, pages, before, seen = 0, 0, None, set()
    info = {}
    out = root / "episodic.jsonl"
    try:
        with out.open("wb") as fh:
            while True:
                params = {"limit": 200, "cold": 1}
                if before:
                    params["before"] = before
                page = json.loads(get(base, tok, "/api/mem/episodic", params, timeout=120))
                msgs = page.get("messages", [])
                for m in msgs:
                    fh.write(json.dumps(m).encode() + b"\n")
                count += len(msgs)
                pages += 1
                info = {
                    "searchedTo": page.get("searchedTo"),
                    "olderExists": page.get("olderExists", False),
                    "total": page.get("total"),
                }
                nxt = page.get("nextBefore") or ""
                # Stop when nothing older remains, the store hands back no cursor,
                # or the cursor stops advancing (guards against an endless loop).
                if not page.get("olderExists") or not nxt or nxt in seen:
                    break
                seen.add(nxt)
                before = nxt
    except Exception as e:  # keep the rest of the backup going
        manifest["errors"].append(f"/api/mem/episodic: {e}")
    manifest["episodicCount"] = count
    manifest["episodicPages"] = pages
    manifest["episodicInfo"] = info
    print(f"  episodic: {count} messages ({pages} pages)")
    return count


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ip", required=True)
    ap.add_argument("--token", required=True)
    ap.add_argument("--dest", default=str(pathlib.Path.home() / "NimbusBackups"))
    a = ap.parse_args()
    base = f"http://{a.ip}"
    tok = a.token

    state = json.loads(get(base, tok, "/api/state"))
    dev = state.get("devName", a.ip).replace("/", "_")
    stamp = datetime.datetime.now().strftime("%Y-%m-%d_%H%M")
    root = pathlib.Path(a.dest).expanduser() / dev / stamp
    root.mkdir(parents=True, exist_ok=True)
    manifest = {
        "device": dev,
        "ip": a.ip,
        "fw": state.get("fw"),
        "when": stamp,
        "files": [],
        "errors": [],
        "warnings": [],
    }

    (root / "state.json").write_bytes(json.dumps(state, indent=1).encode())

    # ---- artifact store: every file, byte-for-byte -------------------------
    files = list_all_files(base, tok, manifest)
    fdir = root / "files"
    for f in files:
        proj, name, size = f["project"], f["name"], f.get("bytes", 0)
        try:
            data = get(base, tok, "/api/files/dl", {"project": proj, "name": name}, timeout=120)
            out = fdir / proj / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(data)
            ok = len(data) == size
            manifest["files"].append(
                {"project": proj, "name": name, "bytes": len(data), "expected": size, "sizeMatch": ok}
            )
            if not ok:
                manifest["errors"].append(f"size mismatch {proj}/{name}: {len(data)} != {size}")
            print(f"  file {proj}/{name} {len(data)}B{'' if ok else '  SIZE MISMATCH'}")
        except Exception as e:  # keep going - a backup with one hole beats none
            manifest["errors"].append(f"download failed {proj}/{name}: {e}")
            print(f"  FAIL {proj}/{name}: {e}", file=sys.stderr)

    # ---- vector DB: paged browse until exhausted ---------------------------
    vectors, offset = [], 0
    while True:
        page = json.loads(get(base, tok, "/api/mem/vector", {"limit": 100, "offset": offset}))
        rows = page.get("entries", [])
        vectors.extend(rows)
        total = page.get("total", 0)
        offset += len(rows)
        if not rows or offset >= total:
            break
    (root / "vectors.json").write_bytes(json.dumps({"total": len(vectors), "entries": vectors}, indent=1).encode())
    print(f"  vectors: {len(vectors)}")

    # ---- episodic history: paged day-streams to JSONL ----------------------
    episodic = export_episodic(base, tok, root, manifest)

    # ---- the owner's standing rules (lane J) + the directive -----------------
    # User data, not secrets: the rules file's whole content and the directive
    # (the latter was never exported before either).
    for path, fname in (("/api/prefs", "prefs.json"),):
        try:
            (root / fname).write_bytes(get(base, tok, path))
        except Exception as e:
            manifest["errors"].append(f"{path}: {e}")
    try:
        orch = json.loads(get(base, tok, "/api/orch"))
        (root / "directive.json").write_bytes(json.dumps({"sysPrompt": orch.get("sysPrompt", "")}, indent=1).encode())
    except Exception as e:
        manifest["errors"].append(f"/api/orch (directive): {e}")

    # ---- scratchpad + usage ------------------------------------------------
    for path, fname in (("/api/mem/scratchpad", "scratchpad.json"), ("/api/orch", "usage.json")):
        try:
            (root / fname).write_bytes(get(base, tok, path))
        except Exception as e:
            manifest["errors"].append(f"{path}: {e}")

    manifest["vectorCount"] = len(vectors)
    (root / "MANIFEST.json").write_bytes(json.dumps(manifest, indent=1).encode())
    print(f"backup -> {root}")
    print(f"{len(files)} files, {len(vectors)} vectors, {episodic} episodic, {len(manifest['errors'])} errors")
    _report(manifest)


def _report(manifest):
    """The warnings and errors on stderr; exit 1 when there is an error (the manifest is already written)."""
    for w in manifest["warnings"]:
        print("  WARNING:", w, file=sys.stderr)
    for e in manifest["errors"]:
        print("  ERROR:", e, file=sys.stderr)
    if manifest["errors"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
