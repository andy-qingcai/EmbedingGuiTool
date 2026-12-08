"""JSON file adapter for the platform's ``KeyValueStore`` port."""

from __future__ import annotations

import json
import os
import tempfile
from collections.abc import Mapping
from pathlib import Path
from typing import Any

from egt.shared.errors import EgtError


class StoreError(EgtError):
    """The store file could not be read or written."""


class JsonFileStore:
    """One JSON document per file, written atomically (temp file + replace).

    A missing file loads as an empty document. A corrupt file raises
    :class:`StoreError` instead of silently resetting the user's settings.
    """

    def __init__(self, path: Path) -> None:
        self._path = Path(path)

    @property
    def path(self) -> Path:
        return self._path

    def load(self) -> dict[str, Any]:
        if not self._path.exists():
            return {}
        try:
            with self._path.open("r", encoding="utf-8") as fh:
                data = json.load(fh)
        except (OSError, ValueError) as exc:
            raise StoreError(f"cannot read {self._path}: {exc}") from exc
        if not isinstance(data, dict):
            raise StoreError(f"{self._path}: expected a JSON object, got {type(data).__name__}")
        return data

    def save(self, data: Mapping[str, Any]) -> None:
        self._path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp_name = tempfile.mkstemp(
            dir=str(self._path.parent), prefix=f".{self._path.name}.", suffix=".tmp"
        )
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as fh:
                json.dump(dict(data), fh, ensure_ascii=False, indent=2, sort_keys=True)
                fh.flush()
                os.fsync(fh.fileno())
            os.replace(tmp_name, self._path)
        except (OSError, TypeError, ValueError) as exc:
            try:
                os.unlink(tmp_name)
            except OSError:
                pass
            raise StoreError(f"cannot write {self._path}: {exc}") from exc
