"""SettingsService tests: defaults, notification, and persistence that never lies."""

from __future__ import annotations

import pytest

from egt.platform.application.settings import SettingsError, SettingsService


class MemoryStore:
    def __init__(self, data: dict | None = None, *, fail_on: str | None = None) -> None:
        self.data = dict(data or {})
        self.saves = 0
        self.fail_on = fail_on

    def load(self) -> dict:
        if self.fail_on == "load":
            raise OSError("disk unavailable")
        return dict(self.data)

    def save(self, data) -> None:
        if self.fail_on == "save":
            raise OSError("disk full")
        self.saves += 1
        self.data = dict(data)


class TestRead:
    def test_default_then_stored_value(self) -> None:
        settings = SettingsService(defaults={"baud": 115200})
        assert settings.get("baud") == 115200
        assert settings.get("missing", "fallback") == "fallback"
        settings = SettingsService(MemoryStore({"baud": 9600}), {"baud": 115200})
        assert settings.get("baud") == 9600

    def test_without_a_store_settings_are_memory_only(self) -> None:
        settings = SettingsService()
        settings.set("k", [1, 2])
        assert settings.get("k") == [1, 2]
        assert settings.has("k") is True

    def test_all_merges_defaults_under_stored_values(self) -> None:
        settings = SettingsService(MemoryStore({"b": 2}), {"a": 1, "b": 0})
        assert settings.all() == {"a": 1, "b": 2}


class TestWrite:
    def test_set_persists_and_notifies(self) -> None:
        store = MemoryStore()
        settings = SettingsService(store)
        seen: list[tuple[str, object]] = []
        settings.subscribe("k", lambda key, value: seen.append((key, value)))
        settings.set("k", "v")
        assert seen == [("k", "v")]
        assert store.data == {"k": "v"}

    def test_unchanged_value_is_a_noop(self) -> None:
        store = MemoryStore({"k": 1})
        settings = SettingsService(store)
        seen: list[object] = []
        settings.subscribe("k", lambda key, value: seen.append(value))
        settings.set("k", 1)
        assert seen == []
        assert store.saves == 0

    def test_unsubscribe_stops_notification(self) -> None:
        settings = SettingsService()
        seen: list[object] = []
        off = settings.subscribe("k", lambda key, value: seen.append(value))
        off()
        settings.set("k", 1)
        assert seen == []

    def test_remove_falls_back_to_default(self) -> None:
        settings = SettingsService(defaults={"k": "default"})
        settings.set("k", "custom")
        settings.remove("k")
        assert settings.get("k") == "default"
        assert settings.has("k") is False


class TestFailures:
    def test_broken_store_is_reported_at_load(self) -> None:
        with pytest.raises(SettingsError, match="disk unavailable"):
            SettingsService(MemoryStore(fail_on="load"))

    def test_failed_save_raises_instead_of_pretending(self) -> None:
        settings = SettingsService(MemoryStore(fail_on="save"))
        with pytest.raises(SettingsError, match="disk full"):
            settings.set("k", 1)
