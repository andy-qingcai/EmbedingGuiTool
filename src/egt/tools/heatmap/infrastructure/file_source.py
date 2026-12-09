"""File ingestion for the heatmap tool: the shared block reader.

:class:`FileSource` and its block size live in the shared source vocabulary
(``egt.shared.sources.file``), once for every byte-consuming tool. This module
keeps the heatmap import path and the ports' error mapping.
"""

from __future__ import annotations

from egt.shared.sources.file import BLOCK_BYTES, FileSource

__all__ = ["BLOCK_BYTES", "FileSource"]
