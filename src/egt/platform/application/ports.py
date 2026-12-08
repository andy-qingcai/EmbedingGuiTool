"""Outbound ports of the platform context (interfaces only, no implementations)."""

from __future__ import annotations

from collections.abc import Mapping
from typing import Any, Protocol


class KeyValueStore(Protocol):
    """Durable key/value storage behind :class:`SettingsService`."""

    def load(self) -> dict[str, Any]:
        """Return the stored document; an empty dict when nothing was stored yet."""

    def save(self, data: Mapping[str, Any]) -> None:
        """Persist the whole document. Failures raise; never pretend to have saved."""
