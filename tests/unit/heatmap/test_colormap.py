"""Colour maps: 256 colours from the minimum to the maximum, the named stops hit closely,
one colour for a missing value whatever the map, and levels clamped to the range."""

from __future__ import annotations

import math

import pytest

from egt.tools.heatmap.presentation import colormap
from egt.tools.heatmap.presentation.colormap import (
    COLORMAPS,
    DEFAULT_COLORMAP,
    LEVELS,
    MISSING_RGB,
    is_colormap,
    level,
    table,
)

NAMES = tuple(COLORMAPS)


def index_of(position: float) -> int:
    """The table entry that stands for ``position`` between 0 and 1."""
    return level(position, 0.0, 1.0)


class TestTable:
    @pytest.mark.parametrize("name", NAMES)
    def test_every_map_has_256_colours_of_8_bits(self, name: str) -> None:
        colours = table(name)
        assert len(colours) == LEVELS
        assert all(len(colour) == 3 for colour in colours)
        assert all(0 <= channel <= 255 for colour in colours for channel in colour)

    def test_grayscale_is_the_identity(self) -> None:
        assert table("grayscale") == tuple((index, index, index) for index in range(LEVELS))

    @pytest.mark.parametrize("name", NAMES)
    def test_the_ends_are_the_outer_stops(self, name: str) -> None:
        stops = colormap._STOPS[name]  # noqa: SLF001
        assert table(name)[0] == stops[0][1]
        assert table(name)[-1] == stops[-1][1]

    @pytest.mark.parametrize("name", NAMES)
    def test_every_stop_is_hit_closely(self, name: str) -> None:
        for position, rgb in colormap._STOPS[name]:  # noqa: SLF001
            made = table(name)[index_of(position)]
            near = all(abs(a - b) <= 3 for a, b in zip(made, rgb, strict=True))
            assert near, f"{name} at {position}"

    def test_fire_is_black_dark_red_and_red_then_yellow_and_white(self) -> None:
        fire = table("fire")
        assert fire[index_of(0.0)] == (0, 0, 0)
        assert fire[index_of(0.25)] == pytest.approx((110, 0, 0), abs=3)
        assert fire[index_of(0.5)] == pytest.approx((220, 40, 0), abs=3)
        assert fire[index_of(1.0)] == (255, 255, 225)

    def test_fire_only_gets_warmer(self) -> None:
        fire = table("fire")
        reds = [colour[0] for colour in fire]
        greens = [colour[1] for colour in fire]
        blues = [colour[2] for colour in fire]
        assert reds == sorted(reds) and greens == sorted(greens) and blues == sorted(blues)
        assert blues[: index_of(0.5)] == [0] * index_of(0.5)  # no blue below the orange

    def test_rainbow_starts_blue_and_ends_red(self) -> None:
        rainbow = table("rainbow")
        assert rainbow[index_of(0.0)] == (0, 0, 200)
        assert rainbow[index_of(1.0)] == (220, 0, 0)
        red, green, blue = rainbow[index_of(0.5)]
        assert green > red and green > blue

    def test_the_maps_are_different(self) -> None:
        assert len({table(name) for name in NAMES}) == len(NAMES)

    def test_the_names_are_the_ones_with_labels(self) -> None:
        assert set(COLORMAPS) == set(colormap._STOPS)  # noqa: SLF001
        assert all(label.strip() for label in COLORMAPS.values())
        assert is_colormap(DEFAULT_COLORMAP) is True


class TestLookup:
    @pytest.mark.parametrize("name", NAMES)
    def test_the_known_maps_are_recognized(self, name: str) -> None:
        assert is_colormap(name) is True

    @pytest.mark.parametrize("name", ["nope", "", "Fire", None, 3, b"fire"])
    def test_anything_else_is_not_a_map(self, name: object) -> None:
        assert is_colormap(name) is False

    def test_an_unknown_map_raises(self) -> None:
        with pytest.raises(ValueError, match="colour map"):
            table("nope")

    def test_a_missing_value_has_a_colour_no_map_contains(self) -> None:
        for name in NAMES:
            assert MISSING_RGB not in table(name), name


class TestLevel:
    def test_the_minimum_is_zero_and_the_maximum_is_255(self) -> None:
        assert level(10.0, 10.0, 20.0) == 0
        assert level(20.0, 10.0, 20.0) == 255

    def test_the_middle_is_127(self) -> None:
        assert level(15.0, 10.0, 20.0) == 127

    def test_outside_values_are_clamped(self) -> None:
        assert level(-1e9, 10.0, 20.0) == 0
        assert level(1e9, 10.0, 20.0) == 255
        assert level(-math.inf, 10.0, 20.0) == 0
        assert level(math.inf, 10.0, 20.0) == 255

    def test_a_missing_value_is_minus_one(self) -> None:
        assert level(math.nan, 10.0, 20.0) == -1

    def test_an_empty_range_puts_everything_at_the_bottom(self) -> None:
        assert level(5.0, 5.0, 5.0) == 0
        assert level(-3.0, 5.0, 5.0) == 0
        assert level(9.0, 5.0, 5.0) == 0

    def test_a_reversed_range_is_an_empty_one(self) -> None:
        assert level(7.0, 10.0, 2.0) == 0

    def test_negative_ranges_work(self) -> None:
        assert level(-10.0, -10.0, 0.0) == 0
        assert level(-5.0, -10.0, 0.0) == 127
        assert level(0.0, -10.0, 0.0) == 255

    def test_levels_never_go_backwards(self) -> None:
        levels = [level(value / 10, -1.0, 7.0) for value in range(-20, 100)]
        assert levels == sorted(levels)

    @pytest.mark.parametrize("value", [None, "5", b"5"])
    def test_something_that_is_not_a_number_is_a_type_error(self, value: object) -> None:
        with pytest.raises(TypeError):
            level(value, 0.0, 1.0)  # type: ignore[arg-type]
