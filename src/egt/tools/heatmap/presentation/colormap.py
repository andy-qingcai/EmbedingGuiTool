"""Colour maps: where a value lies between a minimum and a maximum -> an RGB colour.

Pure Python and free of Qt, so the colours are tested without a QApplication;
:mod:`egt.tools.heatmap.presentation.grid` turns the table into pixels. A value
the device did not supply (NaN) never takes a colour of the map: it has one of
its own, whatever the map.
"""

from __future__ import annotations

import math
from collections.abc import Sequence
from functools import cache

#: Name -> the colours along the way: ``(position 0..1, RGB)``, the first at 0, the last at 1.
_STOPS: dict[str, tuple[tuple[float, tuple[int, int, int]], ...]] = {
    # Black through dark red, red, orange and yellow to a warm white.
    "fire": (
        (0.00, (0, 0, 0)),
        (0.25, (110, 0, 0)),
        (0.50, (220, 40, 0)),
        (0.70, (255, 140, 0)),
        (0.85, (255, 215, 80)),
        (1.00, (255, 255, 225)),
    ),
    "grayscale": ((0.0, (0, 0, 0)), (1.0, (255, 255, 255))),
    # Blue through cyan and green to yellow and red.
    "rainbow": (
        (0.00, (0, 0, 200)),
        (0.25, (0, 215, 215)),
        (0.50, (40, 200, 40)),
        (0.75, (255, 220, 0)),
        (1.00, (220, 0, 0)),
    ),
    # An approximation of the perceptually uniform Viridis: purple, teal, green, yellow.
    "viridis": (
        (0.00, (68, 1, 84)),
        (0.25, (65, 68, 135)),
        (0.50, (33, 145, 140)),
        (0.75, (94, 201, 98)),
        (1.00, (253, 231, 37)),
    ),
}

#: Colour map name -> how it is named in the interface.
COLORMAPS: dict[str, str] = {
    "fire": "火焰",
    "grayscale": "灰度",
    "rainbow": "彩虹",
    "viridis": "Viridis",
}

DEFAULT_COLORMAP = "fire"

#: The colour of a missing value; no map contains it.
MISSING_RGB = (255, 0, 255)

#: Colours per map: one level for every value of a one-byte cell.
LEVELS = 256


def is_colormap(name: object) -> bool:
    """Whether ``name`` is one of the colour maps."""
    return isinstance(name, str) and name in _STOPS


def _interpolate(
    stops: tuple[tuple[float, tuple[int, int, int]], ...], position: float
) -> tuple[int, int, int]:
    """The colour at ``position`` (clamped to 0..1), linear between the neighbours."""
    low, high = stops[0], stops[-1]
    for index in range(1, len(stops)):
        if position <= stops[index][0]:
            low, high = stops[index - 1], stops[index]
            break
    span = high[0] - low[0]
    share = 0.0 if span <= 0 else (position - low[0]) / span
    (red, green, blue), (to_red, to_green, to_blue) = low[1], high[1]
    return (
        round(red + (to_red - red) * share),
        round(green + (to_green - green) * share),
        round(blue + (to_blue - blue) * share),
    )


@cache
def table(name: str) -> tuple[tuple[int, int, int], ...]:
    """The 256 colours of the map, from the minimum to the maximum.

    Raises ``ValueError`` for an unknown name.
    """
    if not is_colormap(name):
        raise ValueError(f"unknown colour map: {name!r}")
    stops = _STOPS[name]
    return tuple(_interpolate(stops, index / (LEVELS - 1)) for index in range(LEVELS))


def level(value: float, minimum: float, maximum: float) -> int:
    """Where ``value`` lies between the two: ``0..255``, or ``-1`` for a missing value (NaN).

    Clamped at both ends. An empty range (``maximum <= minimum``) puts every
    value at the bottom of the map.
    """
    if math.isnan(value):
        return -1
    if maximum <= minimum:
        return 0
    if value <= minimum:
        return 0
    if value >= maximum:
        return LEVELS - 1
    return int((value - minimum) * (LEVELS - 1) / (maximum - minimum))


def pixels(cells: Sequence[float], minimum: float, maximum: float, name: str) -> bytes:
    """``cells`` coloured: four bytes per cell, ``R, G, B, A``, row by row.

    That is the memory layout of a ``QImage`` in ``Format_RGBA8888`` with one
    pixel per cell - whatever the host's byte order. An unknown map raises
    ``ValueError`` before anything is computed.
    """
    colours = table(name)
    out = bytearray(4 * len(cells))
    for index, value in enumerate(cells):
        at = level(value, minimum, maximum)
        red, green, blue = MISSING_RGB if at < 0 else colours[at]
        base = index * 4
        out[base] = red
        out[base + 1] = green
        out[base + 2] = blue
        out[base + 3] = 255
    return bytes(out)
