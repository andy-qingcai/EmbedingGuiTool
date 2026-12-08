"""ToolRegistry tests: registration, duck-typing validation, ordering, removal."""

from __future__ import annotations

import pytest

from egt.platform.application.registry import (
    DuplicateToolError,
    InvalidToolModuleError,
    ToolRegistry,
    validate_tool_module,
)
from egt.platform.domain.tools import ToolDescriptor
from egt.shared.errors import EgtError


class DuckTool:
    """A tool that deliberately does NOT subclass ToolModule (external plugin)."""

    def __init__(self, tool_id: str = "alpha", name: str = "Alpha") -> None:
        self._descriptor = ToolDescriptor(id=tool_id, name=name)

    @property
    def descriptor(self) -> ToolDescriptor:
        return self._descriptor

    def activate(self, host: object) -> None:  # pragma: no cover - never invoked here
        pass


class _NotATool:
    descriptor = "i am a string, not a descriptor"


def make_tool(tool_id: str, name: str | None = None) -> DuckTool:
    return DuckTool(tool_id, name or tool_id.capitalize())


class TestRegister:
    def test_register_and_get_roundtrip(self) -> None:
        registry = ToolRegistry()
        tool = make_tool("alpha")
        registry.register(tool)
        assert registry.get("alpha") is tool
        assert "alpha" in registry
        assert len(registry) == 1

    def test_external_plugin_without_abc_is_accepted(self) -> None:
        # Duck typing: any object with callable activate + valid descriptor works.
        registry = ToolRegistry()
        registry.register(DuckTool())
        assert len(registry) == 1

    def test_duplicate_id_is_rejected(self) -> None:
        registry = ToolRegistry()
        registry.register(make_tool("alpha"))
        with pytest.raises(DuplicateToolError) as excinfo:
            registry.register(make_tool("alpha", "Another Alpha"))
        assert "alpha" in str(excinfo.value)
        assert len(registry) == 1

    @pytest.mark.parametrize(
        ("candidate", "why"),
        [
            (object(), "no activate"),
            (_NotATool(), "descriptor is not a ToolDescriptor"),
        ],
    )
    def test_invalid_modules_are_rejected(self, candidate: object, why: str) -> None:
        registry = ToolRegistry()
        with pytest.raises(InvalidToolModuleError, match="activate|descriptor"):
            registry.register(candidate)
        assert len(registry) == 0

    def test_non_callable_activate_is_rejected(self) -> None:
        class Broken:
            def __init__(self) -> None:
                self.descriptor = ToolDescriptor(id="broken", name="Broken")

            activate = "not callable"  # type: ignore[assignment]

        with pytest.raises(InvalidToolModuleError):
            ToolRegistry().register(Broken())

    def test_descriptor_that_raises_is_rejected(self) -> None:
        class Broken:
            @property
            def descriptor(self) -> ToolDescriptor:
                raise RuntimeError("boom")

            def activate(self, host: object) -> None:  # pragma: no cover
                pass

        with pytest.raises(InvalidToolModuleError, match="boom"):
            ToolRegistry().register(Broken())

    def test_errors_are_egt_errors(self) -> None:
        assert issubclass(DuplicateToolError, EgtError)
        assert issubclass(InvalidToolModuleError, EgtError)


class TestOrdering:
    def test_all_sorts_by_display_name(self) -> None:
        registry = ToolRegistry()
        crc = make_tool("crc", "CRC 计算器")
        alpha = make_tool("alpha", "Alpha 工具")
        mid = make_tool("mid", "Mid 工具")
        registry.register(crc)
        registry.register(alpha)
        registry.register(mid)
        assert registry.all() == (alpha, crc, mid)

    def test_name_ties_break_by_id_for_stability(self) -> None:
        registry = ToolRegistry()
        b = make_tool("b-tool", "Same Name")
        a = make_tool("a-tool", "Same Name")
        registry.register(b)
        registry.register(a)
        assert registry.all() == (a, b)
        # Re-registering in reverse order yields the same sequence.
        registry2 = ToolRegistry()
        registry2.register(a)
        registry2.register(b)
        assert registry2.all() == (a, b)

    def test_ids_sorted(self) -> None:
        registry = ToolRegistry()
        registry.register(make_tool("zeta"))
        registry.register(make_tool("alpha"))
        assert registry.ids() == ("alpha", "zeta")


class TestUnregister:
    def test_unregister_removes_the_tool(self) -> None:
        registry = ToolRegistry()
        registry.register(make_tool("alpha"))
        registry.unregister("alpha")
        assert "alpha" not in registry
        assert len(registry) == 0

    def test_unregister_unknown_raises_key_error(self) -> None:
        with pytest.raises(KeyError):
            ToolRegistry().unregister("ghost")

    def test_get_unknown_raises_key_error(self) -> None:
        with pytest.raises(KeyError):
            ToolRegistry().get("ghost")


class TestValidateToolModule:
    def test_returns_descriptor_for_valid_module(self) -> None:
        tool = make_tool("alpha", "Alpha")
        assert validate_tool_module(tool) is tool.descriptor

    def test_rejects_missing_descriptor(self) -> None:
        class NoDescriptor:
            def activate(self, host: object) -> None:  # pragma: no cover
                pass

        with pytest.raises(InvalidToolModuleError):
            validate_tool_module(NoDescriptor())
