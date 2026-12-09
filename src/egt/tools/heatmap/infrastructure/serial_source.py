"""Serial ingestion for the heatmap tool: the serial tool's published adapter.

The implementation lives in the serial context
(:class:`egt.tools.serial.application.serial_source.SerialFacadeSource`), once
for every consumer. This module only gives it the heatmap tool's name (the one
message that names the tool) and keeps the long-standing import path.
"""

from __future__ import annotations

from egt.tools.serial.application.serial_source import (
    SerialFacadeSource as _SerialFacadeSource,
)

__all__ = ["SerialFacadeSource"]


class SerialFacadeSource(_SerialFacadeSource):
    """``SerialSourcePort`` over the serial facade, as the heatmap tool names itself."""

    def __init__(self, serial_api) -> None:  # noqa: ANN001 - the facade protocol
        super().__init__(serial_api, tool_name="热图")
