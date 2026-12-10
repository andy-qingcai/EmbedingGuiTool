"""Plan parsing and response matching: the data-driven core of the tool."""

from __future__ import annotations

import json

import pytest

from egt.tools.autotest.domain.errors import PlanError
from egt.tools.autotest.domain.matching import ResponseBuffer
from egt.tools.autotest.domain.plan import parse_plan


def _plan(**step_overrides) -> str:
    step = {"name": "s", "send": "AT\r\n", "expect": "OK", **step_overrides}
    return json.dumps({"name": "demo", "steps": [step]}, ensure_ascii=False)


class TestPlan:
    def test_text_send_and_regex_expect(self) -> None:
        plan = parse_plan(_plan(timeout_ms=1500, retries=2, delay_ms=250))
        step = plan.steps[0]
        assert plan.name == "demo"
        assert step.send == b"AT\r\n"
        assert step.expect_text is not None and step.expect_text.pattern == "OK"
        assert step.expect_hex is None
        assert step.timeout_s == 1.5
        assert step.delay_s == 0.25
        assert step.retries == 2

    def test_hex_send_and_expect(self) -> None:
        plan = parse_plan(
            json.dumps(
                {
                    "steps": [
                        {"name": "h", "send_hex": "01 03", "expect_hex": "01 03 02"}
                    ]
                }
            )
        )
        step = plan.steps[0]
        assert step.send == b"\x01\x03"
        assert step.expect_hex == b"\x01\x03\x02"
        assert step.expect_text is None

    def test_delay_only_and_receive_only_steps_are_allowed(self) -> None:
        plan = parse_plan(
            json.dumps(
                {
                    "steps": [
                        {"name": "wait", "delay_ms": 10},
                        {"name": "boot", "expect": "READY", "timeout_ms": 100},
                    ]
                }
            )
        )
        assert plan.steps[0].send is None and plan.steps[0].delay_s == 0.01
        assert plan.steps[1].send is None and plan.steps[1].expect_text is not None

    def test_encoding_is_used_for_text(self) -> None:
        plan = parse_plan(
            json.dumps(
                {"encoding": "gbk", "steps": [{"send": "你好", "expect": "好"}]},
                ensure_ascii=False,
            )
        )
        assert plan.steps[0].send == "你好".encode("gbk")

    @pytest.mark.parametrize(
        ("text", "fragment"),
        [
            ("not json", "不是合法 JSON"),
            ("[]", "顶层必须是"),
            ('{"steps": []}', "非空数组"),
            ('{"steps": [{"name": "x"}]}', "既没有发送"),
            ('{"steps": [{"send": "a", "send_hex": "00"}]}', "不能同时"),
            ('{"steps": [{"send_hex": "0"}]}', "HEX 格式"),
            ('{"steps": [{"send": "a", "expect": "("}]}', "不是合法正则"),
            ('{"steps": [{"send": "a", "timeout_ms": 0}]}', "timeout_ms"),
            ('{"steps": [{"send": "a", "retries": 99}]}', "retries"),
            ('{"steps": [{"send": "a", "unknown": 1}]}', "未知字段"),
            ('{"encoding": "nope", "steps": [{"send": "a"}]}', "不认识的编码"),
            ('{"steps": [{"send": "a"}], "extra": 1}', "未知字段"),
        ],
    )
    def test_invalid_plans_are_rejected(self, text: str, fragment: str) -> None:
        with pytest.raises(PlanError, match=fragment):
            parse_plan(text)

    def test_too_many_steps_are_rejected(self) -> None:
        steps = [{"send": "a"}] * 1001
        with pytest.raises(PlanError, match="步骤太多"):
            parse_plan(json.dumps({"steps": steps}))


class TestMatching:
    def test_hex_match_spans_chunks(self) -> None:
        plan = parse_plan(json.dumps({"steps": [{"send_hex": "00", "expect_hex": "01 03"}]}))
        buffer = ResponseBuffer(plan.steps[0], plan.encoding)
        assert buffer.feed(b"\x00\x01") is False
        assert buffer.feed(b"\x03") is True

    def test_text_regex_spans_chunks(self) -> None:
        plan = parse_plan(json.dumps({"steps": [{"send": "a", "expect": r"VER=\d+"}]}))
        buffer = ResponseBuffer(plan.steps[0], plan.encoding)
        assert buffer.feed(b"VER=") is False
        assert buffer.feed(b"12\r\n") is True

    def test_no_expectation_never_matches(self) -> None:
        plan = parse_plan(json.dumps({"steps": [{"send": "a"}]}))
        buffer = ResponseBuffer(plan.steps[0], plan.encoding)
        assert buffer.feed(b"anything") is False

    def test_buffer_is_bounded_and_marks_overflow(self) -> None:
        from egt.tools.autotest.domain import matching

        plan = parse_plan(json.dumps({"steps": [{"send": "a", "expect": "OK"}]}))
        buffer = ResponseBuffer(plan.steps[0], plan.encoding)
        buffer.feed(b"x" * (matching.MAX_RESPONSE_BYTES + 10))
        assert buffer.overflowed is True
        assert len(buffer.data) == matching.MAX_RESPONSE_BYTES


class TestVariablesAndBlocks:
    def test_save_and_numeric_assertions_parse(self) -> None:
        plan = parse_plan(
            json.dumps(
                {
                    "steps": [
                        {
                            "send_hex": "01 03",
                            "expect_hex": "01 03",
                            "save": "v",
                            "save_hex": "2:2",
                            "save_int": "u16be",
                            "min": 10,
                            "max": 20,
                        }
                    ]
                }
            )
        )
        step = plan.steps[0]
        assert step.save is not None and step.save.name == "v"
        assert (step.save.hex_offset, step.save.hex_length) == (2, 2)
        assert step.assertions is not None
        assert (step.assertions.minimum, step.assertions.maximum) == (10.0, 20.0)

    def test_regex_capture_and_placeholders_parse(self) -> None:
        plan = parse_plan(
            json.dumps(
                {
                    "steps": [
                        {
                            "send": "VER?",
                            "expect": "VER=(\\d+)",
                            "save": "ver",
                            "save_regex": "VER=(\\d+)",
                        },
                        {"send": "SET {{ver}}"},
                        {"send_hex": "01 06 {{ver}}"},
                    ]
                }
            )
        )
        assert plan.steps[0].save is not None
        assert plan.steps[1].send is None and plan.steps[1].send_text == "SET {{ver}}"
        assert plan.steps[2].send_hex == "01 06 {{ver}}"

    def test_if_and_repeat_parse(self) -> None:
        plan = parse_plan(
            json.dumps(
                {
                    "steps": [
                        {
                            "send": "READ",
                            "expect": "(.*)",
                            "save": "x",
                            "save_regex": "(.*)",
                        },
                        {
                            "type": "if",
                            "name": "条件",
                            "condition": {"var": "x", "op": "==", "value": 1},
                            "then": [{"send": "A"}],
                            "else": [{"send": "B"}],
                        },
                        {"type": "repeat", "times": 3, "steps": [{"send": "C"}]},
                    ]
                }
            )
        )
        from egt.tools.autotest.domain.plan import IfStep, RepeatStep

        assert isinstance(plan.steps[1], IfStep) and plan.steps[1].condition.var == "x"
        assert isinstance(plan.steps[2], RepeatStep) and plan.steps[2].times == 3

    @pytest.mark.parametrize(
        ("text", "fragment"),
        [
            ('{"steps": [{"send": "a", "save": "v", "save_hex": "1:2"}]}', "需要 expect"),
            ('{"steps": [{"send": "a", "expect": "a", "save": "v", "save_regex": "a"}]}', "捕获组"),
            ('{"steps": [{"send": "{{missing}}"}]}', "未定义"),
            (
                '{"steps": [{"type": "if", "condition": {"var": "x", "op": "==", "value": 1},'
                ' "then": [{"send": "a"}]}]}',
                "未定义",
            ),
            (
                '{"steps": [{"type": "repeat", "times": 2, "while": {"var": "x", "op": "exists"},'
                ' "steps": [{"send": "a"}]}]}',
                "只能给",
            ),
            (
                '{"steps": [{"type": "if", "condition": {"var": "x", "op": ">", "value": "a"},'
                ' "then": [{"send": "a"}]}]}',
                "必须是数字",
            ),
            ('{"steps": [{"type": "repeat", "times": 2, "steps": []}]}', "不能为空"),
        ],
    )
    def test_new_schema_errors(self, text: str, fragment: str) -> None:
        with pytest.raises(PlanError, match=fragment):
            parse_plan(text)
