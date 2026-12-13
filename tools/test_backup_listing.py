"""backup_device.list_all_files follows the paged listing (lane E2-Z78): the store by offset, then the archive by
cursor (busy asked again, error said), and still reads a released device that sends no "archive" field."""

import importlib.util
import json
import pathlib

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
        answer = pages[key]
        return json.dumps(answer.pop(0) if isinstance(answer, list) else answer).encode()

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
