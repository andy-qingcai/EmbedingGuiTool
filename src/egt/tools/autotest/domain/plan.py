"""The test plan: a JSON list of serial steps, validated before anything runs.

A plan is deliberately data, not code: adding a command means adding one JSON
object, so a production engineer can extend a test without touching Python.
The schema is strict (unknown keys are rejected) because a typo in a field name
would otherwise silently turn a check into a fire-and-forget send.

Example::

    {
      "name": "板卡产测",
      "encoding": "utf-8",
      "steps": [
        {"name": "握手", "send": "AT\\r\\n", "expect": "OK", "timeout_ms": 1000},
        {"name": "读版本", "send_hex": "01 03 00 00 00 01 84 0A",
         "expect_hex": "01 03 02", "timeout_ms": 800, "retries": 1},
        {"name": "等待稳定", "delay_ms": 300}
      ]
    }

A step without ``send``/``send_hex`` is a pure delay. A step with a send but
no expectation passes as soon as the bytes are accepted (use ``delay_ms`` on
the next step to leave the device time to answer).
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
MAX_NAME_CHARS = 120
MAX_STEP_NAME_CHARS = 80
MAX_PAYLOAD_BYTES = 4096
MAX_TIMEOUT_MS = 600_000
MAX_DELAY_MS = 600_000
MAX_RETRIES = 10

_TOP_KEYS = frozenset({"name", "encoding", "steps"})
_STEP_KEYS = frozenset(
    {
        "name",
        "send",
        "send_hex",
        "expect",
        "expect_hex",
        "timeout_ms",
        "delay_ms",
        "retries",
        "continue_on_fail",
    }
)


@dataclass(frozen=True, slots=True)
class StepSpec:
    """One validated step. Times are seconds; the JSON uses milliseconds."""

    name: str
    send: bytes | None
    expect_text: re.Pattern[str] | None
    expect_hex: bytes | None
    timeout_s: float
    delay_s: float
    retries: int
    continue_on_fail: bool

    @property
    def has_expectation(self) -> bool:
        return self.expect_text is not None or self.expect_hex is not None


@dataclass(frozen=True, slots=True)
class TestPlan:
    """A validated plan plus the encoding used to turn text into wire bytes."""

    name: str
    encoding: str
    steps: tuple[StepSpec, ...]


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


def _parse_step(raw: object, index: int, encoding: str) -> StepSpec:
    if not isinstance(raw, dict):
        raise PlanError(f"第 {index + 1} 个步骤必须是 JSON 对象")
    unknown = set(raw) - _STEP_KEYS
    if unknown:
        raise PlanError(
            f"第 {index + 1} 个步骤有未知字段：{', '.join(sorted(unknown))}"
        )
    name = raw.get("name", f"步骤 {index + 1}")
    name = _require_text(name, field=f"第 {index + 1} 个步骤的名称", limit=MAX_STEP_NAME_CHARS)
    send = _bytes_from_step(
        raw, text_key="send", hex_key="send_hex", encoding=encoding, what="发送"
    )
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
    if send is None and expect is None and delay_ms == 0:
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
    )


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
    name = _require_text(
        raw.get("name", "未命名产测"), field="计划名称", limit=MAX_NAME_CHARS
    )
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
    if len(steps_raw) > MAX_STEPS:
        raise PlanError(f"步骤太多（最多 {MAX_STEPS} 个）")
    steps = tuple(_parse_step(step, index, encoding) for index, step in enumerate(steps_raw))
    return TestPlan(name=name, encoding=encoding, steps=steps)
