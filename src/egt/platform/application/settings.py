"""Application service for user settings.

Settings are a flat document with dotted keys (``serial.last_baudrate``). The
service is thread-safe; change callbacks run synchronously on the thread that
called :meth:`set` (in practice the GUI thread).
"""

from __future__ import annotations

import threading
from collections.abc import Callable, Mapping
from typing import Any

from egt.platform.application.ports import KeyValueStore
from egt.shared.errors import EgtError

SettingsListener = Callable[[str, Any], None]


class SettingsError(EgtError):
    """Settings could not be loaded or persisted (reported, never swallowed)."""


class SettingsService:
    """Typed access to settings with defaults, change notification and lazy persistence."""

    def __init__(
        self,
        store: KeyValueStore | None = None,
        defaults: Mapping[str, Any] | None = None,
    ) -> None:
        self._store = store
        self._defaults: dict[str, Any] = dict(defaults or {})
        self._data: dict[str, Any] = {}
        self._listeners: dict[str, list[SettingsListener]] = {}
        self._lock = threading.RLock()
        if store is not None:
            try:
                self._data = dict(store.load())
            except Exception as exc:  # noqa: BLE001 - never hide a broken store
                raise SettingsError(f"could not load settings: {exc}") from exc

    def get(self, key: str, default: Any | None = None) -> Any:
        """Value for ``key``: stored value, else the default, else ``default``."""
        with self._lock:
            return self._data.get(key, self._defaults.get(key, default))

    def set(self, key: str, value: Any, *, save: bool = True) -> None:
        """Store ``value`` under ``key`` and notify listeners (only when the value changed)."""
        with self._lock:
            previous = self._data.get(key)
            if key in self._data and previous == value:
                return
            self._data[key] = value
            listeners = list(self._listeners.get(key, ()))
        if save:
            self.save()
        for listener in listeners:
            listener(key, value)

    def subscribe(self, key: str, listener: SettingsListener) -> Callable[[], None]:
        """Call ``listener(key, value)`` whenever ``key`` changes; returns the unsubscriber."""
        with self._lock:
            self._listeners.setdefault(key, []).append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                listeners = self._listeners.get(key)
                if listeners and listener in listeners:
                    listeners.remove(listener)

        return _unsubscribe

    def all(self) -> dict[str, Any]:
        """Stored values merged over defaults (a copy)."""
        with self._lock:
            return {**self._defaults, **self._data}

    def has(self, key: str) -> bool:
        """Whether ``key`` was explicitly stored."""
        with self._lock:
            return key in self._data

    def remove(self, key: str, *, save: bool = True) -> None:
        """Forget ``key``; subsequent reads fall back to the default."""
        with self._lock:
            existed = self._data.pop(key, None) is not None
        if existed and save:
            self.save()

    def save(self) -> None:
        """Persist now. Without a store this is a no-op; a failing store raises."""
        if self._store is None:
            return
        with self._lock:
            data = dict(self._data)
        try:
            self._store.save(data)
        except Exception as exc:  # noqa: BLE001 - a failed save must be visible
            raise SettingsError(f"could not save settings: {exc}") from exc
