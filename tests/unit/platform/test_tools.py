"""ToolDescriptor tests: identity rules of the platform's only domain object."""

from __future__ import annotations

import pytest

from egt.platform.domain.tools import ToolDescriptor, ToolDescriptorError


class TestValid:
    @pytest.mark.parametrize("tool_id", ["serial", "crc", "a", "tool.with-dots_and_9"])
    def test_accepted_ids(self, tool_id: str) -> None:
        assert ToolDescriptor(tool_id, "名称").id == tool_id

    def test_defaults_and_str(self) -> None:
        tool = ToolDescriptor("serial", "串口调试")
        assert (tool.version, tool.description) == ("0.1.0", "")
        assert str(tool) == "串口调试 (serial 0.1.0)"

    def test_is_immutable(self) -> None:
        tool = ToolDescriptor("serial", "x")
        with pytest.raises(AttributeError):
            tool.name = "y"  # type: ignore[misc]


@pytest.mark.parametrize(
    "tool_id", ["", "Serial", "1abc", "-abc", "_x", "a b", "a/b", "a" * 65, "é"]
)
def test_rejected_ids(tool_id: str) -> None:
    with pytest.raises(ToolDescriptorError, match="invalid tool id"):
        ToolDescriptor(tool_id, "name")


@pytest.mark.parametrize("name", ["", "   "])
def test_blank_name_is_rejected(name: str) -> None:
    with pytest.raises(ToolDescriptorError, match="blank"):
        ToolDescriptor("serial", name)
