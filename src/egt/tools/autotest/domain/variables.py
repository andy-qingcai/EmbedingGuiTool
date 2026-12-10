"""Variables saved from replies, and the value tests that use them.

Variables are plain data: a variable holds the text a regex captured, the raw
bytes a ``save_hex`` slice produced, and optionally a number for range checks.
Substitution is deliberately textual (``{{name}}``) so the JSON plan stays
readable; a HEX send can only embed a variable that has raw bytes.
"""

from __future__ import annotations

import re
from dataclasses import dataclass

from egt.shared.codecs import HexFormatError, format_hex, parse_hex
from egt.tools.autotest.domain.errors import AutotestError
from egt.tools.autotest.domain.plan import Condition, SaveSpec

_PLACEHOLDER = re.compile(r"\{\{\s*([A-Za-z_][A-Za-z0-9_]*)\s*\}\}")


@dataclass(frozen=True, slots=True)
class SavedValue:
    """One variable: display text, raw bytes (when the source had bytes), number."""

    text: str
    raw: bytes | None = None
    number: float | int | None = None


class VariableLookupError(AutotestError):
    """A placeholder or condition names a variable that is not defined yet."""


class ValueFormatError(AutotestError):
    """A saved value cannot be interpreted as the requested number."""


def extract_value(
    save: SaveSpec, received: bytes, encoding: str
) -> SavedValue:
    """Apply ``save`` to the reply; raises :class:`ValueFormatError` on a bad slice."""
    if save.regex is not None:
        text = received.decode(encoding, errors="replace")
        match = save.regex.search(text)
        if match is None:
            raise ValueFormatError("回复里没有匹配 save_regex 的内容")
        value = match.group(1)
        number = None
        if save.integer_format is not None:
            number = _parse_number_text(value)
        return SavedValue(text=value, number=number)
    assert save.hex_offset is not None and save.hex_length is not None
    start = save.hex_offset
    end = start + save.hex_length
    if end > len(received):
        raise ValueFormatError(
            f"回复只有 {len(received)} 字节，取不到 {start}:{save.hex_length}"
        )
    raw = received[start:end]
    number = None
    if save.integer_format is not None:
        number = _parse_number_bytes(save.integer_format, raw)
    return SavedValue(text=format_hex(raw), raw=raw, number=number)


def _parse_number_text(text: str) -> int:
    try:
        return int(text.strip(), 10)
    except ValueError as exc:
        try:
            return int(text.strip(), 0)
        except ValueError:
            raise ValueFormatError(f"「{text}」不是整数") from exc


def _parse_number_bytes(fmt: str, raw: bytes) -> int:
    size = {"u8": 1, "u16be": 2, "u16le": 2, "u32be": 4, "u32le": 4,
            "s16be": 2, "s16le": 2, "s32be": 4, "s32le": 4}[fmt]
    if len(raw) < size:
        raise ValueFormatError(f"要按 {fmt} 解释，但只有 {len(raw)} 字节")
    data = raw[:size]
    if fmt == "u8":
        return data[0]
    endian = "little" if fmt.endswith("le") else "big"
    return int.from_bytes(data, endian, signed=fmt.startswith("s"))


def substitute_text(template: str, variables: dict[str, SavedValue]) -> str:
    def replace(match: re.Match[str]) -> str:
        name = match.group(1)
        value = variables.get(name)
        if value is None:
            raise VariableLookupError(f"变量 {name!r} 还没有值")
        return value.text

    return _PLACEHOLDER.sub(replace, template)


def substitute_hex(template: str, variables: dict[str, SavedValue]) -> str:
    def replace(match: re.Match[str]) -> str:
        name = match.group(1)
        value = variables.get(name)
        if value is None:
            raise VariableLookupError(f"变量 {name!r} 还没有值")
        if value.raw is None:
            raise VariableLookupError(f"变量 {name!r} 没有原始字节，不能用于 send_hex")
        return format_hex(value.raw)

    return _PLACEHOLDER.sub(replace, template)


def parse_hex_template(template: str) -> bytes:
    try:
        return parse_hex(template)
    except HexFormatError as exc:
        raise ValueFormatError(f"发送 HEX 格式错误：{exc}") from exc


def check_assertions(
    save: SaveSpec,
    value: SavedValue,
    minimum: float | None,
    maximum: float | None,
    equals: float | None,
) -> None:
    """Raise :class:`ValueFormatError` when the saved number violates the check."""
    if value.number is None:
        raise ValueFormatError(f"变量「{save.name}」没有数值，无法做范围判断")
    number = float(value.number)
    if minimum is not None and number < minimum:
        raise ValueFormatError(f"变量「{save.name}」={value.number} < min={minimum}")
    if maximum is not None and number > maximum:
        raise ValueFormatError(f"变量「{save.name}」={value.number} > max={maximum}")
    if equals is not None and number != equals:
        raise ValueFormatError(f"变量「{save.name}」={value.number} != {equals}")


def condition_holds(condition, variables: dict[str, SavedValue]) -> bool:  # noqa: ANN001
    """Evaluate a plan condition; missing variables are an error (not silent false)."""
    assert isinstance(condition, Condition)
    value = variables.get(condition.var)
    if condition.op == "exists":
        return value is not None
    if condition.op == "not_exists":
        return value is None
    if value is None:
        raise VariableLookupError(f"条件引用的变量 {condition.var!r} 还没有值")
    if condition.op in (">", "<", ">=", "<="):
        if value.number is None:
            raise ValueFormatError(
                f"变量「{condition.var}」没有数值，不能做 {condition.op} 比较"
            )
        left = float(value.number)
        right = float(condition.value)  # validated as a number at parse time
        return {
            ">": left > right,
            "<": left < right,
            ">=": left >= right,
            "<=": left <= right,
        }[condition.op]
    left_text = value.text
    right_text = str(condition.value)
    numeric_right = isinstance(condition.value, (int, float)) and not isinstance(
        condition.value, bool
    )
    if value.number is not None and numeric_right:
        equal = float(value.number) == float(condition.value)
    else:
        equal = left_text == right_text
    return equal if condition.op == "==" else not equal
