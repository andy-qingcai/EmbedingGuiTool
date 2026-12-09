"""Parser specifications: *how* the bytes of a data source become named numbers.

A :class:`ParserSpec` is an immutable value object - the one thing the user
configures about the processing stage. The text kinds describe one line at a
time (:mod:`egt.tools.plot.domain.parsing`); the binary kind describes
fixed-length frames (:mod:`egt.tools.plot.domain.frame_decoder`). The spec
round-trips through a JSON-safe dict so the display can keep it in the settings.

Only the fields of the *active* kind matter and are checked. The others are
carried along untouched, so the user can switch kinds back and forth without
losing what was typed for the others.
"""

from __future__ import annotations

import re
from collections.abc import Mapping
from dataclasses import dataclass, replace
from enum import Enum

from egt.tools.plot.domain.errors import ParserSpecError


class ParseKind(str, Enum):
    """How a source's bytes are turned into rows of named numbers."""

    AUTO = "auto"  # key=value pairs when the line has any, else delimited numbers
    DELIMITED = "delimited"  # columns split by a delimiter; one number per column
    KEY_VALUE = "key_value"  # ``name=value`` / ``name:value`` pairs; the key names the series
    REGEX = "regex"  # a user pattern with named groups; the group names name the series
    BINARY = "binary"  # fixed-length frames: optional header + a struct format


#: Byte-order prefixes :attr:`ParserSpec.byte_order` may take (little / big endian).
BYTE_ORDERS = ("<", ">")

#: Longest literal delimiter accepted for the DELIMITED kind.
MAX_DELIMITER_LENGTH = 8


def coerce_kind(value: ParseKind | str | None) -> ParseKind:
    """``value`` as a :class:`ParseKind`; anything unknown is a :class:`ParserSpecError`."""
    if isinstance(value, ParseKind):
        return value
    if isinstance(value, str):
        try:
            return ParseKind(value.strip().lower())
        except ValueError:
            pass
    raise ParserSpecError(f"未知的解析方式：{value!r}")


def split_field_names(text: str) -> tuple[str, ...]:
    """Field names typed as one string, separated by commas and/or whitespace."""
    return tuple(name for name in re.split(r"[,\s]+", text) if name)


@dataclass(frozen=True, slots=True)
class ParserSpec:
    """How bytes of a source become rows of named numbers (see :class:`ParseKind`)."""

    kind: ParseKind = ParseKind.AUTO
    # ---- text kinds ----
    #: DELIMITED: ``None`` = automatic (a comma when the line has one, else
    #: whitespace); a single space ``" "`` = runs of whitespace; anything else is
    #: a literal separator (``"\\t"`` for a tab, ``";"`` ...).
    delimiter: str | None = None
    #: DELIMITED: whether the first line names the columns (``None`` = detect:
    #: it is a header when none of its tokens starts with a number).
    header: bool | None = None
    #: REGEX: the pattern; it must define at least one named group.
    pattern: str = ""
    # ---- binary kind ----
    #: BINARY: frame header as hex (``"AA 55"``); empty for a headerless stream.
    frame_header_hex: str = ""
    #: BINARY: total bytes per frame, header included.
    frame_length: int = 0
    #: BINARY: ``"<"`` (little endian) or ``">"`` (big endian).
    byte_order: str = "<"
    #: BINARY: ``struct`` field codes without a byte-order prefix, e.g. ``"BB8sB"``.
    field_format: str = ""
    #: BINARY: one name per numeric field; empty names the fields ``f1, f2, ...``.
    field_names: tuple[str, ...] = ()

    @property
    def is_binary(self) -> bool:
        return self.kind is ParseKind.BINARY

    def validated(self) -> ParserSpec:
        """The same spec, once the active kind's fields proved usable.

        Raises :class:`ParserSpecError` when they are not - e.g. a regex that
        does not compile or has no named group, a blank delimiter, a struct
        format that is not one. The fields of the other kinds are not looked at.
        """
        if self.kind is ParseKind.BINARY:
            from egt.tools.plot.domain.frame_decoder import frame_layout

            frame_layout(self)
        else:
            from egt.tools.plot.domain.parsing import validate_text_spec

            validate_text_spec(self)
        return self

    def replacing(self, **changes: object) -> ParserSpec:
        """A copy with some fields changed (``kind`` may be given as a string)."""
        if "kind" in changes and changes["kind"] is not None:
            changes["kind"] = coerce_kind(changes["kind"])
        return replace(self, **changes)

    @classmethod
    def binary(cls, **fields: object) -> ParserSpec:
        """A BINARY spec; unknown fields default, ``field_names`` may be typed as a string."""
        names = fields.get("field_names")
        if isinstance(names, str):
            fields["field_names"] = split_field_names(names)
        return cls(kind=ParseKind.BINARY, **fields)

    def to_dict(self) -> dict[str, object]:
        """A JSON-safe dict of every field (``to_dict`` -> ``from_dict`` round-trips)."""
        out: dict[str, object] = {"kind": self.kind.value}
        if self.delimiter is not None:
            out["delimiter"] = self.delimiter
        if self.header is not None:
            out["header"] = self.header
        out["pattern"] = self.pattern
        out["frame_header_hex"] = self.frame_header_hex
        out["frame_length"] = self.frame_length
        out["byte_order"] = self.byte_order
        out["field_format"] = self.field_format
        out["field_names"] = list(self.field_names)
        return out

    @classmethod
    def from_dict(cls, data: Mapping[str, object]) -> ParserSpec:
        """The spec a :meth:`to_dict` dict describes.

        Lenient by design - a settings file must never keep the tool from
        starting: an unknown kind, a missing key or a value of the wrong type
        falls back to that field's default. The result is *not* validated;
        call :meth:`validated` to find out whether it is usable.
        """
        try:
            kind = coerce_kind(data.get("kind", ParseKind.AUTO))
        except ParserSpecError:
            kind = ParseKind.AUTO
        delimiter = data.get("delimiter")
        header = data.get("header")
        order = data.get("byte_order")
        length = data.get("frame_length")
        hex_text = data.get("frame_header_hex")
        pattern = data.get("pattern")
        field_format = data.get("field_format")
        return cls(
            kind=kind,
            delimiter=delimiter if isinstance(delimiter, str) and delimiter else None,
            header=header if isinstance(header, bool) else None,
            pattern=pattern if isinstance(pattern, str) else "",
            frame_header_hex=hex_text if isinstance(hex_text, str) else "",
            frame_length=(
                length
                if isinstance(length, int) and not isinstance(length, bool) and length >= 0
                else 0
            ),
            byte_order=order if order in BYTE_ORDERS else "<",
            field_format=field_format if isinstance(field_format, str) else "",
            field_names=_names(data.get("field_names")),
        )


def _names(value: object) -> tuple[str, ...]:
    if isinstance(value, str):
        return split_field_names(value)
    if isinstance(value, (list, tuple)):
        stripped = (part.strip() for part in value if isinstance(part, str))
        return tuple(name for name in stripped if name)
    return ()
