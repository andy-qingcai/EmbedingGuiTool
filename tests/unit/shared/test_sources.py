"""The shared source vocabulary: one implementation, both tools point at it.

These are guard rails for the de-duplication itself: if a tool ever grows its
own copy of these DTOs, ports or adapters again, the identity checks below
fail.
"""

from __future__ import annotations

from egt.shared.sources import (
    FileSource,
    RawChunk,
    SourceError,
    SourceInfo,
    SourceKind,
    SourcePort,
)
from egt.tools.heatmap.application import dtos as heatmap_dtos
from egt.tools.heatmap.application import ports as heatmap_ports
from egt.tools.heatmap.infrastructure import file_source as heatmap_file
from egt.tools.heatmap.infrastructure import serial_source as heatmap_serial
from egt.tools.plot.application import dtos as plot_dtos
from egt.tools.plot.application import ports as plot_ports
from egt.tools.plot.infrastructure import file_source as plot_file
from egt.tools.plot.infrastructure import serial_source as plot_serial
from egt.tools.serial.application.serial_source import SerialFacadeSource


def test_both_tools_speak_the_same_value_objects() -> None:
    for dtos in (plot_dtos, heatmap_dtos):
        assert dtos.SourceKind is SourceKind
        assert dtos.SourcePort is SourcePort
        assert dtos.SourceInfo is SourceInfo
        assert dtos.RawChunk is RawChunk
    assert plot_ports.SourceError is heatmap_ports.SourceError is SourceError


def test_the_file_adapter_is_the_shared_one() -> None:
    assert plot_file.FileSource is heatmap_file.FileSource is FileSource
    assert plot_file.BLOCK_BYTES == heatmap_file.BLOCK_BYTES


def test_the_serial_adapter_is_published_once_by_the_serial_tool() -> None:
    # Each tool only adds its name (the one message that names it), not a copy.
    assert issubclass(plot_serial.SerialFacadeSource, SerialFacadeSource)
    assert issubclass(heatmap_serial.SerialFacadeSource, SerialFacadeSource)
    assert plot_serial.SerialFacadeSource is not heatmap_serial.SerialFacadeSource


def test_a_source_info_carries_the_text_hints_with_defaults() -> None:
    info = SourceInfo("s1", SourceKind.SERIAL, "sensor")
    assert info.is_open is False and info.error is None
    assert info.encoding == "utf-8" and info.line_framed is False
    assert len(RawChunk("s1", 1, b"abc")) == 3
