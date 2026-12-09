"""Domain errors of the heatmap context (pure Python, no dependencies)."""

from __future__ import annotations

from egt.shared.errors import EgtError


class HeatmapToolError(EgtError):
    """Base class for every error raised on purpose in the heatmap context."""


class FrameSpecError(HeatmapToolError, ValueError):
    """A :class:`~egt.tools.heatmap.domain.spec.FrameSpec` is invalid (a bad header, a frame
    that cannot hold its values, an unknown cell format).

    A *specification* problem, never a data problem: bytes that are not part of any
    frame are skipped and counted.
    """


class StoreError(HeatmapToolError):
    """The frame store was used against its contract (a programming error)."""


class SourceNotFoundError(HeatmapToolError):
    """No data source with this id: unknown, or already gone."""
