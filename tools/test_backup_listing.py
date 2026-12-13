"""backup_device.list_all_files follows the paged listing (lane E2-Z78): the store by offset, then the archive by
cursor (busy asked again, error said), and still reads a released device that sends no "archive" field."""

import email.message
import importlib.util
import json
import pathlib
import urllib.error

_spec = importlib.util.spec_from_file_location("backup_device", pathlib.Path(__file__).with_name("backup_device.py"))
BACKUP = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(BACKUP)


def _row(project, name, ro=False):
    return {"project": project, "name": name, "bytes": 1, **({"readOnly": True} if ro else {})}


def _serve(pages, monkeypatch):
    asked = []

    def fake_get(base, tok, path, params=None, timeout=30):
        key = json.dumps(params, sort_keys=True)
        asked.append(key)
        if len(asked) > 50:  # a missing bound fails at once instead of hanging
            raise AssertionError(f"asked {len(asked)} times")
        answer = pages[key]
        one = (
            answer.pop(0)
            if isinstance(answer, list) and len(answer) > 1
            else (answer[0] if isinstance(answer, list) else answer)
        )
        if one == "raise":
            raise OSError("connection reset")
        if one == 503:
            hdrs = email.message.Message()
            hdrs["Retry-After"] = "2"
            raise urllib.error.HTTPError("http://x" + path, 503, "busy", hdrs, None)
        return json.dumps(one).encode()

    monkeypatch.setattr(BACKUP, "get", fake_get)
    return asked


def _k(**p):
    return json.dumps(p, sort_keys=True)


def test_store_pages_then_the_archive_cursor_busy_asked_again(monkeypatch):
    pages = {
        _k(limit=1000, offset=0): {
            "more": True,
            "nextOffset": 1,
            "files": [_row("a", "1"), _row("telegram-9", "d/x.jpg", True)],
            "archive": {"state": "more", "cursor": "d/9/1"},
        },
        _k(limit=1000, offset=1): {
            "more": False,
            "nextOffset": 2,
            "files": [_row("a", "2"), _row("telegram-9", "d/x.jpg", True)],
        },
        _k(arc="d/9/1"): [
            {"files": [], "archive": {"state": "busy", "cursor": "d/9/1"}},
            {"files": [_row("telegram-9", "d/y.jpg", True)], "archive": {"state": "done"}},
        ],
    }
    asked = _serve(pages, monkeypatch)
    manifest = {"errors": []}
    files = BACKUP.list_all_files("http://x", "t", manifest, wait=lambda s: None)
    names = [f["project"] + "/" + f["name"] for f in files]
    assert names == ["a/1", "telegram-9/d/x.jpg", "a/2", "telegram-9/d/y.jpg"]
    assert asked.count(_k(arc="d/9/1")) == 2
    assert manifest["errors"] == []


def test_an_archive_error_is_said_in_the_manifest(monkeypatch):
    pages = {_k(limit=1000, offset=0): {"more": False, "files": [], "archive": {"state": "error", "cursor": "d/9/3"}}}
    _serve(pages, monkeypatch)
    manifest = {"errors": []}
    assert BACKUP.list_all_files("http://x", "t", manifest, wait=lambda s: None) == []
    assert manifest["errors"] and "error at d/9/3" in manifest["errors"][0]


def test_a_released_device_without_the_archive_field_reads_as_before(monkeypatch):
    pages = {_k(limit=1000, offset=0): {"more": False, "files": [_row("a", "1"), _row("telegram-9", "d/x.jpg", True)]}}
    _serve(pages, monkeypatch)
    manifest = {"errors": []}
    assert len(BACKUP.list_all_files("http://x", "t", manifest)) == 2
    assert manifest["errors"] == []
    # The old route lists only its newest 50 saved Telegram media: the backup says it is partial.
    assert manifest["warnings"] == [
        "this device's firmware lists only its newest 50 saved Telegram media; the rest are not in this backup"
    ]


def test_a_busy_archive_is_bounded_and_said(monkeypatch):
    busy = {"files": [], "archive": {"state": "busy", "cursor": "d/9/1"}}
    pages = {_k(limit=1000, offset=0): busy, _k(arc="d/9/1"): [busy]}
    asked = _serve(pages, monkeypatch)
    waits = []
    manifest = {"errors": []}
    BACKUP.list_all_files("http://x", "t", manifest, wait=waits.append)
    assert asked.count(_k(arc="d/9/1")) == 10 and len(waits) == 10
    assert "busy at d/9/1" in manifest["errors"][-1]


def test_a_503_is_waited_out_and_a_listing_it_cannot_finish_is_said(monkeypatch):
    pages = {
        _k(limit=1000, offset=0): [
            503,
            {"more": False, "files": [_row("a", "1")], "archive": {"state": "more", "cursor": "d/9/1"}},
        ],
        _k(arc="d/9/1"): [503],
    }
    _serve(pages, monkeypatch)
    waits = []
    manifest = {"errors": []}
    files = BACKUP.list_all_files("http://x", "t", manifest, wait=waits.append)
    assert [f["name"] for f in files] == ["1"]  # what was listed is kept
    assert waits[0] == 2.0  # Retry-After
    assert "not listed to the end" in manifest["errors"][-1] and "busy 10 times" in manifest["errors"][-1]


def test_a_cursor_that_does_not_move_and_unread_are_said(monkeypatch):
    pages = {
        _k(limit=1000, offset=0): {
            "more": False,
            "files": [],
            "archive": {"state": "more", "cursor": "d/9/1", "unread": True},
        },
        _k(arc="d/9/1"): {"files": [], "archive": {"state": "more", "cursor": "d/9/1"}},
    }
    _serve(pages, monkeypatch)
    manifest = {"errors": []}
    BACKUP.list_all_files("http://x", "t", manifest, wait=lambda s: None)
    assert any("unread" in e for e in manifest["errors"])
    assert any("did not move" in e for e in manifest["errors"])


def test_a_store_page_that_fails_is_said_and_names_the_store(monkeypatch):
    _serve({_k(limit=1000, offset=0): "raise"}, monkeypatch)
    manifest = {"errors": []}
    assert BACKUP.list_all_files("http://x", "t", manifest, wait=lambda s: None) == []
    assert len(manifest["errors"]) == 1
    assert "artifact store" in manifest["errors"][0] and "Telegram media were not followed" in manifest["errors"][0]


def test_unread_then_503s_on_the_archive_both_reach_the_manifest(monkeypatch):
    pages = {
        _k(limit=1000, offset=0): {
            "more": False,
            "files": [],
            "archive": {"state": "more", "cursor": "d/9/1", "unread": True},
        },
        _k(arc="d/9/1"): [503],
    }
    _serve(pages, monkeypatch)
    manifest = {"errors": []}
    BACKUP.list_all_files("http://x", "t", manifest, wait=lambda s: None)
    assert any("unread" in e for e in manifest["errors"])
    assert any("saved Telegram media not listed to the end" in e and "busy 10 times" in e for e in manifest["errors"])
