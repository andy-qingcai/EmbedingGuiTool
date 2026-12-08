"""JsonFileStore tests: round trip, atomic replace and honest failures."""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from egt.platform.infrastructure.json_store import JsonFileStore, StoreError


def test_missing_file_loads_empty(tmp_path: Path) -> None:
    assert JsonFileStore(tmp_path / "s" / "settings.json").load() == {}


def test_round_trip_keeps_unicode_and_structure(tmp_path: Path) -> None:
    store = JsonFileStore(tmp_path / "settings.json")
    data = {"serial.name": "串口一", "nested": {"a": [1, 2.5, None, True]}}
    store.save(data)
    assert store.load() == data
    assert json.loads(store.path.read_text(encoding="utf-8")) == data


def test_save_creates_parent_directories(tmp_path: Path) -> None:
    store = JsonFileStore(tmp_path / "a" / "b" / "settings.json")
    store.save({"k": 1})
    assert store.path.exists()


def test_save_leaves_no_temp_files_behind(tmp_path: Path) -> None:
    store = JsonFileStore(tmp_path / "settings.json")
    store.save({"k": 1})
    store.save({"k": 2})
    assert [p.name for p in tmp_path.iterdir()] == ["settings.json"]


def test_corrupt_file_raises_instead_of_resetting(tmp_path: Path) -> None:
    path = tmp_path / "settings.json"
    path.write_text("{not json", encoding="utf-8")
    with pytest.raises(StoreError, match="cannot read"):
        JsonFileStore(path).load()


def test_non_object_document_is_rejected(tmp_path: Path) -> None:
    path = tmp_path / "settings.json"
    path.write_text("[1, 2]", encoding="utf-8")
    with pytest.raises(StoreError, match="JSON object"):
        JsonFileStore(path).load()


def test_unserialisable_value_fails_and_keeps_the_old_file(tmp_path: Path) -> None:
    store = JsonFileStore(tmp_path / "settings.json")
    store.save({"k": "old"})
    with pytest.raises(StoreError, match="cannot write"):
        store.save({"k": object()})
    assert store.load() == {"k": "old"}
