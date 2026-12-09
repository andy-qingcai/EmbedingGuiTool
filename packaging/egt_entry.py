"""Frozen entry point: the same CLI as ``python -m egt``.

PyInstaller analyzes this file; it imports the real ``main`` so the frozen
build contains exactly the application the source tree runs.
"""

from __future__ import annotations

from egt.app.cli import main

if __name__ == "__main__":
    raise SystemExit(main())
