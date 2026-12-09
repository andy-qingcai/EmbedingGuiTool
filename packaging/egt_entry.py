"""Frozen entry point: the same CLI as ``python -m egt``.

PyInstaller analyzes this file; it imports the real ``main`` so the frozen
build contains exactly the application the source tree runs.

A windowed build (``console=False``) starts with ``sys.stdout`` /
``sys.stderr`` set to ``None`` on Windows: ``--version`` and the startup
error path would then fail while writing. Pointing them at the null device
keeps the CLI contract ("exit 0, print the version") identical to the
source run; the smoke script accepts empty console output.
"""

from __future__ import annotations

import os
import sys

from egt.app.cli import main

_null_stream = None


def ensure_std_streams() -> None:
    """Give a windowed build working streams when Python created none."""
    global _null_stream
    if sys.stdout is not None and sys.stderr is not None:
        return
    if _null_stream is None:
        _null_stream = open(os.devnull, "w", encoding="utf-8")
    if sys.stdout is None:
        sys.stdout = _null_stream
    if sys.stderr is None:
        sys.stderr = _null_stream


ensure_std_streams()

if __name__ == "__main__":
    raise SystemExit(main())
