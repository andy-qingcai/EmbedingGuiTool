"""The test plan: a validated, data-driven sequence of serial steps.

The plan is deliberately data, not code: adding a command is adding one JSON
object, so a production engineer can extend a test without touching Python.
The schema is strict (unknown keys are rejected) because a typo in a field name
would otherwise silently turn a check into a fire-and-forget send.

Supported steps
---------------
* an **action** (the default): send text/hex, wait for a regex/byte reply,
  optionally save part of the reply into a variable and assert its numeric range;
* an **if** block: run ``then`` or ``else`` steps based on a variable condition;
* a **repeat** block: run nested steps a fixed number of times, or while a
  variable condition holds (bounded by ``max_iterations``).

Variables are written by ``save`` (with ``save_regex`` or ``save_hex``) and
referenced in later sends/conditions as ``{{name}}``. A ``save_int`` format
turns the saved bytes/text into a number for ``min`` / ``max`` / ``equals``.
"""

from __future__ import annotations

import codecs
import json
import re
from dataclasses import dataclass
from typing import Any

from egt.shared.codecs import HexFormatError, parse_hex
from egt.tools.autotest.domain.errors import PlanError

MAX_STEPS = 1000
MAX_DEPTH = 5
MAX_NAME_CHARS = 120
MAX_STEP_NAME_CHARS = 80
MAX_PAYLOAD_BYTES = 4096
MAX_TIMEOUT_MS = 600_000
MAX_DELAY_MS = 600_000
MAX_RETRIES = 10
MAX_REPEAT = 10_000

_IDENTIFIER = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_PLACEHOLDER = re.compile(r"\{\{\s*([A-Za-z_][A-Za-z0-9_]*)\s*\}\}")
_SAVE_HEX = re.compile(r"^\s*(\d+)\s*:\s*(\d+)\s*$")

SAVE_INT_FORMATS = frozenset(
    {"u8", "u16be", "u16le", "u32be", "u32le", "s16be", "s16le", "s32be", "s32le"}
)
CONDITION_OPS = frozenset({"==", "!=", ">", "<", ">=", "<=", "exists", "not_exists"})

_TOP_KEYS = frozenset({"name", "encoding", "steps"})
_ACTION_KEYS = frozenset(
    {
        "type",
        "name",
        "send",
        "send_hex",
        "expect",
        "expect_hex",
        "timeout_ms",
        "delay_ms",
        "retries",
        "continue_on_fail",
        "save",
        "save_regex",
        "save_hex",
        "save_int",
        "min",
        "max",
        "equals",
    }
)
_IF_KEYS = frozenset({"type", "name", "condition", "then", "else"})
_REPEAT_KEYS = frozenset(
    {"type", "name", "times", "while", "max_iterations", "interval_ms", "steps"}
)
_CONDITION_KEYS = frozenset({"var", "op", "value"})


@dataclass(frozen=True, slots=True)
class SaveSpec:
    """Where a variable comes from and how it is interpreted."""

    name: str
    regex: re.Pattern[str] | None = None
    hex_offset: int | None = None
    hex_length: int | None = None
    integer_format: str | None = None

    @property
    def uses_regex(self) -> bool:
        return self.regex is not None


@dataclass(frozen=True, slots=True)
class AssertionSpec:
    """Numeric checks applied to the value a step just saved."""

    minimum: float | None = None
    maximum: float | None = None
    equals: float | None = None


@dataclass(frozen=True, slots=True)
class Condition:
    """A variable test used by an if block or a while loop."""

    var: str
    op: str
    value: object = None


@dataclass(frozen=True, slots=True)
class StepSpec:
    """One action step. Times are seconds; the JSON uses milliseconds."""

    name: str
    send: bytes | None
    expect_text: re.Pattern[str] | None
    expect_hex: bytes | None
    timeout_s: float
    delay_s: float
    retries: int
    continue_on_fail: bool
    send_text: str | None = None
    send_hex: str | None = None
    save: SaveSpec | None = None
    assertions: AssertionSpec | None = None

    @property
    def has_expectation(self) -> bool:
        return self.expect_text is not None or self.expect_hex is not None


@dataclass(frozen=True, slots=True)
class IfStep:
    name: str
    condition: Condition
    then_steps: tuple[Step, ...]
    else_steps: tuple[Step, ...]


@dataclass(frozen=True, slots=True)
class RepeatStep:
    name: str
    times: int | None
    while_condition: Condition | None
    max_iterations: int
    interval_s: float
    steps: tuple[Step, ...]


Step = StepSpec | IfStep | RepeatStep


@dataclass(frozen=True, slots=True)
class TestPlan:
    """A validated plan plus the encoding used to turn text into wire bytes."""

    name: str
    encoding: str
    steps: tuple[Step, ...]


def _require_text(value: object, *, field: str, limit: int, allow_empty: bool = False) -> str:
    if not isinstance(value, str):
        raise PlanError(f"{field} 必须是字符串")
    text = value
    if not allow_empty and not text.strip():
        raise PlanError(f"{field} 不能为空")
    if len(text) > limit:
        raise PlanError(f"{field} 太长（最多 {limit} 个字符）")
    return text


def _require_int(value: object, *, field: str, low: int, high: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise PlanError(f"{field} 必须是整数")
    if not low <= value <= high:
        raise PlanError(f"{field} 必须在 {low}..{high} 之间")
    return value


def _require_bool(value: object, *, field: str) -> bool:
    if not isinstance(value, bool):
        raise PlanError(f"{field} 必须是 true 或 false")
    return value


def _require_number(value: object, *, field: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise PlanError(f"{field} 必须是数字")
    return float(value)


def _identifier(value: object, *, field: str) -> str:
    text = _require_text(value, field=field, limit=MAX_STEP_NAME_CHARS)
    if not _IDENTIFIER.fullmatch(text):
        raise PlanError(f"{field} 必须是字母/下划线开头的标识符：{text!r}")
    return text


def _placeholders(text: str) -> set[str]:
    return {match.group(1) for match in _PLACEHOLDER.finditer(text)}


def _bytes_from_step(
    step: dict[str, Any], *, text_key: str, hex_key: str, encoding: str, what: str
) -> bytes | None:
    text_value = step.get(text_key)
    hex_value = step.get(hex_key)
    if text_value is not None and hex_value is not None:
        raise PlanError(f"步骤「{step.get('name', '')}」不能同时有 {text_key} 和 {hex_key}")
    if text_value is None and hex_value is None:
        return None
    if text_value is not None:
        text = _require_text(text_value, field=f"{what}文本", limit=MAX_PAYLOAD_BYTES)
        try:
            payload = text.encode(encoding)
        except UnicodeEncodeError as exc:
            raise PlanError(f"{what}文本无法用 {encoding} 编码：{exc}") from exc
    else:
        raw = _require_text(hex_value, field=f"{what} HEX", limit=MAX_PAYLOAD_BYTES * 3)
        try:
            payload = parse_hex(raw)
        except HexFormatError as exc:
            raise PlanError(f"{what} HEX 格式错误：{exc}") from exc
        if not payload:
            raise PlanError(f"{what} HEX 不能为空")
    if len(payload) > MAX_PAYLOAD_BYTES:
        raise PlanError(f"{what} 超过 {MAX_PAYLOAD_BYTES} 字节")
    return payload


def _parse_send(
    step: dict[str, Any], encoding: str
) -> tuple[bytes | None, str | None, str | None]:
    """Return ``(resolved_bytes, text_template, hex_template)``."""
    text_value = step.get("send")
    hex_value = step.get("send_hex")
    if text_value is not None and hex_value is not None:
        raise PlanError(f"步骤「{step.get('name', '')}」不能同时有 send 和 send_hex")
    if text_value is not None:
        text = _require_text(text_value, field="发送文本", limit=MAX_PAYLOAD_BYTES)
        if _placeholders(text):
            return None, text, None
        try:
            return text.encode(encoding), None, None
        except UnicodeEncodeError as exc:
            raise PlanError(f"发送文本无法用 {encoding} 编码：{exc}") from exc
    if hex_value is not None:
        template = _require_text(hex_value, field="发送 HEX", limit=MAX_PAYLOAD_BYTES * 3)
        if _placeholders(template):
            return None, None, template
        try:
            payload = parse_hex(template)
        except HexFormatError as exc:
            raise PlanError(f"发送 HEX 格式错误：{exc}") from exc
        if not payload:
            raise PlanError("发送 HEX 不能为空")
        if len(payload) > MAX_PAYLOAD_BYTES:
            raise PlanError(f"发送超过 {MAX_PAYLOAD_BYTES} 字节")
        return payload, None, None
    return None, None, None


def _parse_save(step: dict[str, Any]) -> SaveSpec | None:
    name_value = step.get("save")
    regex_value = step.get("save_regex")
    hex_value = step.get("save_hex")
    integer_format = step.get("save_int")
    if name_value is None:
        if regex_value is not None or hex_value is not None or integer_format is not None:
            raise PlanError("save_regex / save_hex / save_int 需要同时给 save")
        return None
    name = _identifier(name_value, field="save")
    if (regex_value is None) == (hex_value is None):
        raise PlanError(f"变量「{name}」必须且只能给 save_regex 或 save_hex 之一")
    if regex_value is not None:
        pattern = _require_text(regex_value, field=f"变量「{name}」的 save_regex", limit=4096)
        try:
            compiled = re.compile(pattern)
        except re.error as exc:
            raise PlanError(f"变量「{name}」的 save_regex 不是合法正则：{exc}") from exc
        if compiled.groups != 1:
            raise PlanError(f"变量「{name}」的 save_regex 必须正好有一个捕获组")
        return SaveSpec(
            name=name,
            regex=compiled,
            integer_format=_parse_int_format(integer_format, name),
        )
    match = _SAVE_HEX.fullmatch(str(hex_value))
    if match is None:
        raise PlanError(f"变量「{name}」的 save_hex 必须是 \"偏移:长度\"（如 3:2）")
    offset, length = int(match.group(1)), int(match.group(2))
    if length < 1 or length > MAX_PAYLOAD_BYTES:
        raise PlanError(f"变量「{name}」的 save_hex 长度必须在 1..{MAX_PAYLOAD_BYTES}")
    return SaveSpec(
        name=name,
        hex_offset=offset,
        hex_length=length,
        integer_format=_parse_int_format(integer_format, name),
    )


def _parse_int_format(value: object, name: str) -> str | None:
    if value is None:
        return None
    if not isinstance(value, str) or value not in SAVE_INT_FORMATS:
        raise PlanError(
            f"变量「{name}」的 save_int 必须是 {', '.join(sorted(SAVE_INT_FORMATS))} 之一"
        )
    return value


def _parse_assertions(step: dict[str, Any], save: SaveSpec | None) -> AssertionSpec | None:
    minimum = step.get("min")
    maximum = step.get("max")
    equals = step.get("equals")
    if minimum is None and maximum is None and equals is None:
        return None
    if save is None or save.integer_format is None:
        raise PlanError("min / max / equals 需要 save 且 save_int")
    lo = None if minimum is None else _require_number(minimum, field="min")
    hi = None if maximum is None else _require_number(maximum, field="max")
    eq = None if equals is None else _require_number(equals, field="equals")
    if lo is not None and hi is not None and lo > hi:
        raise PlanError("min 不能大于 max")
    return AssertionSpec(minimum=lo, maximum=hi, equals=eq)


def _parse_condition(raw: object, *, field: str) -> Condition:
    if not isinstance(raw, dict):
        raise PlanError(f"{field} 必须是 JSON 对象")
    unknown = set(raw) - _CONDITION_KEYS
    if unknown:
        raise PlanError(f"{field} 有未知字段：{', '.join(sorted(unknown))}")
    var = _identifier(raw.get("var"), field=f"{field}.var")
    op = raw.get("op")
    if not isinstance(op, str) or op not in CONDITION_OPS:
        raise PlanError(f"{field}.op 必须是 {', '.join(sorted(CONDITION_OPS))} 之一")
    if op in ("exists", "not_exists"):
        if "value" in raw:
            raise PlanError(f"{field}：{op} 不接受 value")
        return Condition(var=var, op=op)
    if "value" not in raw:
        raise PlanError(f"{field}：{op} 需要 value")
    value = raw["value"]
    if op in (">", "<", ">=", "<="):
        value = _require_number(value, field=f"{field}.value")
    elif not isinstance(value, (str, int, float, bool)):
        raise PlanError(f"{field}.value 必须是字符串、数字或布尔值")
    return Condition(var=var, op=op, value=value)


def _parse_action(raw: dict[str, Any], index: int, encoding: str, path: str) -> StepSpec:
    name = raw.get("name", f"步骤 {index + 1}")
    name = _require_text(name, field=f"{path} 的名称", limit=MAX_STEP_NAME_CHARS)
    send, send_text, send_hex = _parse_send(raw, encoding)
    expect = _bytes_from_step(
        raw, text_key="expect", hex_key="expect_hex", encoding=encoding, what="期望"
    )
    expect_text: re.Pattern[str] | None = None
    expect_hex: bytes | None = None
    if raw.get("expect") is not None:
        pattern = _require_text(
            raw["expect"], field=f"步骤「{name}」的 expect", limit=MAX_PAYLOAD_BYTES
        )
        try:
            expect_text = re.compile(pattern)
        except re.error as exc:
            raise PlanError(f"步骤「{name}」的 expect 不是合法正则：{exc}") from exc
    if raw.get("expect_hex") is not None:
        expect_hex = expect
    timeout_ms = _require_int(
        raw.get("timeout_ms", 1000),
        field=f"步骤「{name}」的 timeout_ms",
        low=1,
        high=MAX_TIMEOUT_MS,
    )
    delay_ms = _require_int(
        raw.get("delay_ms", 0), field=f"步骤「{name}」的 delay_ms", low=0, high=MAX_DELAY_MS
    )
    retries = _require_int(
        raw.get("retries", 0), field=f"步骤「{name}」的 retries", low=0, high=MAX_RETRIES
    )
    continue_on_fail = _require_bool(
        raw.get("continue_on_fail", False), field=f"步骤「{name}」的 continue_on_fail"
    )
    save = _parse_save(raw)
    assertions = _parse_assertions(raw, save)
    if save is not None and expect is None:
        raise PlanError(f"步骤「{name}」的 save 需要 expect 或 expect_hex")
    if send is None and send_text is None and send_hex is None and expect is None and delay_ms == 0:
        raise PlanError(f"步骤「{name}」既没有发送/期望，也没有延时")
    return StepSpec(
        name=name,
        send=send,
        expect_text=expect_text,
        expect_hex=expect_hex,
        timeout_s=timeout_ms / 1000.0,
        delay_s=delay_ms / 1000.0,
        retries=retries,
        continue_on_fail=continue_on_fail,
        send_text=send_text,
        send_hex=send_hex,
        save=save,
        assertions=assertions,
    )


def _parse_steps(raw_steps: object, encoding: str, *, depth: int, path: str) -> tuple[Step, ...]:
    if depth > MAX_DEPTH:
        raise PlanError(f"嵌套超过 {MAX_DEPTH} 层")
    if not isinstance(raw_steps, list):
        raise PlanError(f"{path} 必须是数组")
    return tuple(
        _parse_step(step, index, encoding, f"{path}[{index + 1}]", depth)
        for index, step in enumerate(raw_steps)
    )


def _parse_step(raw: object, index: int, encoding: str, path: str, depth: int) -> Step:
    if not isinstance(raw, dict):
        raise PlanError(f"{path} 必须是 JSON 对象")
    step_type = raw.get("type", "action")
    if step_type == "action":
        unknown = set(raw) - _ACTION_KEYS
        if unknown:
            raise PlanError(f"{path} 有未知字段：{', '.join(sorted(unknown))}")
        return _parse_action(raw, index, encoding, path)
    if step_type == "if":
        unknown = set(raw) - _IF_KEYS
        if unknown:
            raise PlanError(f"{path} 有未知字段：{', '.join(sorted(unknown))}")
        name = _require_text(
            raw.get("name", f"如果 {index + 1}"), field=f"{path} 的名称", limit=MAX_STEP_NAME_CHARS
        )
        condition = _parse_condition(raw.get("condition"), field=f"{path}.condition")
        then_steps = _parse_steps(
            raw.get("then", []), encoding, depth=depth + 1, path=f"{path}.then"
        )
        else_steps = _parse_steps(
            raw.get("else", []), encoding, depth=depth + 1, path=f"{path}.else"
        )
        if not then_steps and not else_steps:
            raise PlanError(f"{path} 的 then/else 不能都为空")
        return IfStep(name=name, condition=condition, then_steps=then_steps, else_steps=else_steps)
    if step_type == "repeat":
        unknown = set(raw) - _REPEAT_KEYS
        if unknown:
            raise PlanError(f"{path} 有未知字段：{', '.join(sorted(unknown))}")
        name = _require_text(
            raw.get("name", f"重复 {index + 1}"), field=f"{path} 的名称", limit=MAX_STEP_NAME_CHARS
        )
        times_raw = raw.get("times")
        while_raw = raw.get("while")
        if (times_raw is None) == (while_raw is None):
            raise PlanError(f"{path} 必须且只能给 times 或 while 之一")
        times = None
        while_condition = None
        max_iterations = 1
        if times_raw is not None:
            times = _require_int(times_raw, field=f"{path}.times", low=1, high=MAX_REPEAT)
        else:
            while_condition = _parse_condition(while_raw, field=f"{path}.while")
            max_iterations = _require_int(
                raw.get("max_iterations", 1000),
                field=f"{path}.max_iterations",
                low=1,
                high=MAX_REPEAT,
            )
        interval_ms = _require_int(
            raw.get("interval_ms", 0), field=f"{path}.interval_ms", low=0, high=MAX_DELAY_MS
        )
        steps = _parse_steps(raw.get("steps", []), encoding, depth=depth + 1, path=f"{path}.steps")
        if not steps:
            raise PlanError(f"{path} 的 steps 不能为空")
        return RepeatStep(
            name=name,
            times=times,
            while_condition=while_condition,
            max_iterations=max_iterations,
            interval_s=interval_ms / 1000.0,
            steps=steps,
        )
    raise PlanError(f"{path} 的 type 必须是 action / if / repeat，收到 {step_type!r}")


def _walk_steps(steps: tuple[Step, ...]):
    for step in steps:
        yield step
        if isinstance(step, IfStep):
            yield from _walk_steps(step.then_steps)
            yield from _walk_steps(step.else_steps)
        elif isinstance(step, RepeatStep):
            yield from _walk_steps(step.steps)


def _validate_references(steps: tuple[Step, ...], saves: set[str]) -> None:
    for step in _walk_steps(steps):
        if isinstance(step, StepSpec):
            for template in (step.send_text, step.send_hex):
                if template is not None:
                    for name in _placeholders(template):
                        if name not in saves:
                            raise PlanError(f"步骤「{step.name}」引用了未定义的变量 {name!r}")
        condition = None
        if isinstance(step, IfStep):
            condition = step.condition
        elif isinstance(step, RepeatStep) and step.while_condition is not None:
            condition = step.while_condition
        if condition is not None and condition.var not in saves:
            raise PlanError(f"步骤「{step.name}」的条件引用了未定义的变量 {condition.var!r}")


def parse_plan(text: str) -> TestPlan:
    """Validate ``text`` and return the plan; every failure is a Chinese :class:`PlanError`."""
    try:
        raw = json.loads(text)
    except json.JSONDecodeError as exc:
        raise PlanError(
            f"计划不是合法 JSON：第 {exc.lineno} 行第 {exc.colno} 列：{exc.msg}"
        ) from exc
    if not isinstance(raw, dict):
        raise PlanError("计划顶层必须是 JSON 对象")
    unknown = set(raw) - _TOP_KEYS
    if unknown:
        raise PlanError(f"计划有未知字段：{', '.join(sorted(unknown))}")
    name = _require_text(raw.get("name", "未命名产测"), field="计划名称", limit=MAX_NAME_CHARS)
    encoding = raw.get("encoding", "utf-8")
    if not isinstance(encoding, str) or not encoding.strip():
        raise PlanError("encoding 必须是非空字符串")
    try:
        codecs.lookup(encoding)
    except LookupError as exc:
        raise PlanError(f"不认识的编码：{encoding}") from exc
    steps_raw = raw.get("steps")
    if not isinstance(steps_raw, list) or not steps_raw:
        raise PlanError("steps 必须是非空数组")
    steps = _parse_steps(steps_raw, encoding, depth=1, path="steps")
    action_count = sum(1 for step in _walk_steps(steps) if isinstance(step, StepSpec))
    if action_count > MAX_STEPS:
        raise PlanError(f"动作步骤太多（最多 {MAX_STEPS} 个）")
    saves = {
        step.save.name
        for step in _walk_steps(steps)
        if isinstance(step, StepSpec) and step.save is not None
    }
    _validate_references(steps, saves)
    return TestPlan(name=name, encoding=encoding, steps=steps)
