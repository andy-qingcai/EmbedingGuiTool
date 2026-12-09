"""Frame specifications: *how* the bytes of a source become frames of a matrix.

A :class:`FrameSpec` is an immutable value object - the one thing the user
configures about the processing stage. It describes fixed-length binary frames:

    header | bytes to skip | rows x cols values of one width | the rest of the frame
    AA 55  | seq, length   | 24 x 32 uint8                   | checksum

The header may be empty; the bytes to skip and the rest may be zero. The spec
round-trips through a JSON-safe dict so the display can keep it in the settings.
"""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, replace

#: ``array`` type code and size in bytes of every cell format a spec may name.
CELL_FORMATS: dict[str, tuple[str, int]] = {
    "B": ("B", 1),  # uint8
    "b": ("b", 1),  # int8
    "H": ("H", 2),  # uint16
    "h": ("h", 2),  # int16
    "I": ("I", 4),  # uint32
    "i": ("i", 4),  # int32
    "f": ("f", 4),  # float32
}

#: Byte-order prefixes :attr:`FrameSpec.byte_order` may take (little / big endian).
BYTE_ORDERS = ("<", ">")

#: Longest header a spec may declare.
MAX_HEADER_BYTES = 16
#: Most values one frame may hold (16384 = 128 x 128).
MAX_CELLS = 16_384
#: Longest frame a spec may declare.
MAX_FRAME_BYTES = 65_536
#: Most bytes a frame may carry between its header and its first value.
MAX_CELL_OFFSET = 256

DEFAULT_ROWS = 8
DEFAULT_COLS = 8


def is_count(value: object) -> bool:
    """Whether ``value`` is a plain ``int`` (``True`` / ``False`` are not counts)."""
    return isinstance(value, int) and not isinstance(value, bool)


@dataclass(frozen=True, slots=True)
class FrameSpec:
    """How the bytes of a source become frames of ``rows x cols`` values."""

    #: Header that marks where a frame starts, as hex (``"AA 55"``); empty = headerless.
    header_hex: str = ""
    rows: int = DEFAULT_ROWS
    cols: int = DEFAULT_COLS
    #: One of the keys of :data:`CELL_FORMATS`.
    cell_format: str = "B"
    #: ``"<"`` (little endian) or ``">"`` (big endian).
    byte_order: str = "<"
    #: Bytes between the header and the first value (a sequence number, a length...).
    cell_offset: int = 0
    #: Bytes per frame, header included; ``0`` = exactly header + offset + values. A larger
    #: frame leaves room for what follows the values (a checksum).
    frame_length: int = 0

    @property
    def cells(self) -> int:
        """``rows * cols`` as typed (not checked here: see :meth:`validated`)."""
        return self.rows * self.cols if is_count(self.rows) and is_count(self.cols) else 0

    def validated(self) -> FrameSpec:
        """The same spec, once it proved able to describe frames.

        Raises :class:`FrameSpecError` when it cannot: a header that is not
        pairs of hex digits, a dimension that is not a positive integer or too
        many values, an unknown cell format or byte order, a frame that is
        shorter than what it must hold or longer than :data:`MAX_FRAME_BYTES`.
        """
        from egt.tools.heatmap.domain.frame_decoder import frame_layout

        frame_layout(self)
        return self

    def replacing(self, **changes: object) -> FrameSpec:
        """A copy with some fields changed."""
        return replace(self, **changes)

    def to_dict(self) -> dict[str, object]:
        """A JSON-safe dict of every field (``to_dict`` -> ``from_dict`` round-trips)."""
        return {
            "header_hex": self.header_hex,
            "rows": self.rows,
            "cols": self.cols,
            "cell_format": self.cell_format,
            "byte_order": self.byte_order,
            "cell_offset": self.cell_offset,
            "frame_length": self.frame_length,
        }

    @classmethod
    def from_dict(cls, data: Mapping[str, object]) -> FrameSpec:
        """The spec a :meth:`to_dict` dict describes.

        Lenient by design - a settings file must never keep the tool from
        starting: a missing key or a value of the wrong type falls back to that
        field's default. The result is *not* validated; call :meth:`validated`
        to find out whether it is usable.
        """
        rows, cols = data.get("rows"), data.get("cols")
        header_hex = data.get("header_hex")
        cell_format = data.get("cell_format")
        order = data.get("byte_order")
        return cls(
            header_hex=header_hex if isinstance(header_hex, str) else "",
            rows=rows if is_count(rows) and rows >= 1 else DEFAULT_ROWS,
            cols=cols if is_count(cols) and cols >= 1 else DEFAULT_COLS,
            cell_format=cell_format if isinstance(cell_format, str) else "B",
            byte_order=order if order in BYTE_ORDERS else "<",
            cell_offset=_count_or(data.get("cell_offset"), 0),
            frame_length=_count_or(data.get("frame_length"), 0),
        )


def _count_or(value: object, default: int) -> int:
    return value if is_count(value) and value >= 0 else default
