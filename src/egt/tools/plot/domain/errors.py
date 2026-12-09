"""Domain errors of the plot-tool context (pure Python, no dependencies)."""

from __future__ import annotations

from egt.shared.errors import EgtError


class PlotToolError(EgtError):
    """Base class for every error raised on purpose in the plot-tool context."""


class ParserSpecError(PlotToolError, ValueError):
    """A :class:`ParserSpec` is invalid (bad regex, bad struct format, bad frame length).

    A *specification* problem, never a data problem: lines that do not match are
    simply unparsed and counted.
    """


class StoreError(PlotToolError):
    """The series store was used against its contract (a programming error)."""


class SourceNotFoundError(PlotToolError):
    """No data source with this id: unknown, or already gone."""
