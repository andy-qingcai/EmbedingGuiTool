"""The values of one frame: decoded for drawing, summarised for the colour range.

Pure Python and no numpy (a rule of this repository): ``array`` converts a
frame's values at C speed, and a NaN marks a value the device did not supply.
"""

from __future__ import annotations

import math
import sys
from array import array
from collections.abc import Sequence

from egt.tools.heatmap.domain.errors import StoreError
from egt.tools.heatmap.domain.frame_decoder import FrameLayout

_NAN = math.nan
_INF = math.inf

#: The byte order ``array`` reads on this machine (``"<"`` little / ``">"`` big endian).
NATIVE_BYTE_ORDER = "<" if sys.byteorder == "little" else ">"


def decode_cells(data: bytes, layout: FrameLayout) -> array:
    """The ``rows * cols`` values of one frame as ``array('d')``, in stream order.

    A float32 NaN stays NaN (the device's "no reading"); an infinity is never a
    usable value and becomes NaN as well. Raises :class:`StoreError` when
    ``data`` does not hold exactly one frame's values.
    """
    if len(data) != layout.cell_bytes:
        raise StoreError(f"一帧应有 {layout.cell_bytes} 字节的数值，收到 {len(data)} 字节")
    raw = array(layout.array_code)
    raw.frombytes(data)
    if layout.cell_size > 1 and layout.byte_order != NATIVE_BYTE_ORDER:
        raw.byteswap()
    values = array("d", raw)
    if layout.is_float:
        values = array(
            "d",
            (value if value == value and -_INF < value < _INF else _NAN for value in values),
        )
    return values


def cell_range(values: Sequence[float]) -> tuple[float, float] | None:
    """Smallest and largest finite value of ``values``; ``None`` when there is none."""
    finite = [value for value in values if value == value and -_INF < value < _INF]
    if not finite:
        return None
    return min(finite), max(finite)
