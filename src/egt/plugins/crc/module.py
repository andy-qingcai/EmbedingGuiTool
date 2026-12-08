"""Entry-point shim for the CRC tool.

``pyproject.toml`` declares the tool entry point as
``egt.plugins.crc.module:CrcToolModule`` while the implementation lives in the
presentation layer (``egt.plugins.crc.presentation.module``). This thin
re-export makes both import paths point at the same class.
"""

from __future__ import annotations

from egt.plugins.crc.presentation.module import CrcToolModule

__all__ = ["CrcToolModule"]
