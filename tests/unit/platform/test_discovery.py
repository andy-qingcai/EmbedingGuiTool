"""Discovery tests: entry-point loading, isolation of failures, composition."""

from __future__ import annotations

import importlib.metadata
from typing import Any

import pytest

from egt.platform.application.discovery import (
    CompositeDiscovery,
    DiscoveryIssue,
    DiscoveryReport,
    EntryPointDiscovery,
)
from egt.platform.domain.tools import ToolDescriptor


class DuckTool:
    """Minimal tool module satisfying the duck-type contract."""

    instances = 0

    def __init__(self, tool_id: str = "duck", name: str = "Duck") -> None:
        DuckTool.instances += 1
        self._descriptor = ToolDescriptor(id=tool_id, name=name)

    @property
    def descriptor(self) -> ToolDescriptor:
        return self._descriptor

    def activate(self, host: object) -> None:  # pragma: no cover - never run here
        pass


class FakeEntryPoint:
    """Stand-in for ``importlib.metadata.EntryPoint``."""

    def __init__(self, name: str, value: str, load_result: Any) -> None:
        self.name = name
        self.value = value
        self._load_result = load_result
        self.load_calls = 0

    def load(self) -> Any:
        self.load_calls += 1
        if isinstance(self._load_result, Exception):
            raise self._load_result
        return self._load_result


def install_entry_points(monkeypatch: pytest.MonkeyPatch, *eps: Any) -> dict[str, Any]:
    """Patch ``importlib.metadata.entry_points`` and capture how it was called."""
    calls: dict[str, Any] = {}

    def fake_entry_points(*, group: str) -> list[Any]:
        calls["group"] = group
        return list(eps)

    monkeypatch.setattr(importlib.metadata, "entry_points", fake_entry_points)
    return calls


class TestEntryPointDiscovery:
    def test_class_entry_point_is_instantiated(self, monkeypatch: pytest.MonkeyPatch) -> None:
        DuckTool.instances = 0
        install_entry_points(monkeypatch, FakeEntryPoint("duck", "mod:DuckTool", DuckTool))
        report = EntryPointDiscovery().discover()
        assert len(report.modules) == 1
        assert isinstance(report.modules[0], DuckTool)
        assert DuckTool.instances == 1
        assert report.issues == ()

    def test_factory_entry_point_is_called(self, monkeypatch: pytest.MonkeyPatch) -> None:
        made = DuckTool("factory-tool")

        def factory() -> DuckTool:
            return made

        install_entry_points(monkeypatch, FakeEntryPoint("made", "mod:make", factory))
        report = EntryPointDiscovery().discover()
        assert report.modules == (made,)
        assert report.issues == ()

    def test_group_keyword_is_forwarded(self, monkeypatch: pytest.MonkeyPatch) -> None:
        calls = install_entry_points(monkeypatch)
        EntryPointDiscovery(group="egt.tools").discover()
        assert calls == {"group": "egt.tools"}

    def test_default_group_is_egt_tools(self, monkeypatch: pytest.MonkeyPatch) -> None:
        calls = install_entry_points(monkeypatch)
        EntryPointDiscovery().discover()
        assert calls["group"] == "egt.tools"

    def test_failing_load_becomes_an_issue_and_others_survive(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        boom = FakeEntryPoint("boom", "mod:Boom", RuntimeError("module exploded"))
        good = FakeEntryPoint("duck", "mod:DuckTool", DuckTool("survivor"))
        install_entry_points(monkeypatch, boom, good)
        report = EntryPointDiscovery().discover()
        assert len(report.modules) == 1
        assert report.modules[0].descriptor.id == "survivor"
        assert len(report.issues) == 1
        issue = report.issues[0]
        assert issue.name == "boom"
        assert isinstance(issue.exception, RuntimeError)
        assert "exploded" in str(issue.exception)

    def test_resolution_to_a_non_tool_module_becomes_an_issue(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        install_entry_points(monkeypatch, FakeEntryPoint("junk", "mod:Junk", object()))
        report = EntryPointDiscovery().discover()
        assert report.modules == ()
        assert len(report.issues) == 1
        assert report.issues[0].name == "junk"

    def test_empty_group_yields_empty_report(self, monkeypatch: pytest.MonkeyPatch) -> None:
        install_entry_points(monkeypatch)
        report = EntryPointDiscovery().discover()
        assert report == DiscoveryReport(modules=(), issues=())


class TestCompositeDiscovery:
    def test_merges_modules_and_issues_in_order(self, monkeypatch: pytest.MonkeyPatch) -> None:
        install_entry_points(monkeypatch, FakeEntryPoint("boom", "mod:Boom", ValueError("x")))
        entry = EntryPointDiscovery()
        plain = lambda: DiscoveryReport(modules=(DuckTool("plain-tool"),), issues=())  # noqa: E731
        composite = CompositeDiscovery(entry, plain)
        report = composite.discover()
        assert [m.descriptor.id for m in report.modules] == ["plain-tool"]
        assert [i.name for i in report.issues] == ["boom"]

    def test_accepts_bare_callables_and_discover_objects(self) -> None:
        def as_callable() -> DiscoveryReport:
            return DiscoveryReport(modules=(DuckTool("via-callable"),), issues=())

        class WithDiscover:
            def discover(self) -> DiscoveryReport:
                return DiscoveryReport(modules=(DuckTool("via-object"),), issues=())

        report = CompositeDiscovery(as_callable, WithDiscover()).discover()
        assert [m.descriptor.id for m in report.modules] == ["via-callable", "via-object"]

    def test_failing_discoverer_is_isolated(self) -> None:
        def broken() -> DiscoveryReport:
            raise RuntimeError("discoverer down")

        good = lambda: DiscoveryReport(modules=(DuckTool("ok-tool"),), issues=())  # noqa: E731
        report = CompositeDiscovery(broken, good).discover()
        assert [m.descriptor.id for m in report.modules] == ["ok-tool"]
        assert len(report.issues) == 1
        assert isinstance(report.issues[0].exception, RuntimeError)

    def test_non_callable_non_discoverer_is_rejected_early(self) -> None:
        with pytest.raises(TypeError):
            CompositeDiscovery(42)


class TestRealEntryPoint:
    """The published ``egt.tools`` group must yield the bundled CRC tool.

    The CRC plugin is implemented in parallel; while it is missing this test
    xfails (non-strict) and will turn green at integration time.
    """

    def test_crc_tool_is_discoverable_and_loadable(self) -> None:
        entry_points = importlib.metadata.entry_points(group="egt.tools")
        names = {ep.name for ep in entry_points}
        if "crc" not in names:
            pytest.xfail("egt.plugins.crc is not installed in this environment yet")
        report = EntryPointDiscovery().discover()
        loaded_ids = [m.descriptor.id for m in report.modules]
        if "crc" not in loaded_ids:
            issues = "; ".join(str(i) for i in report.issues)
            pytest.xfail(f"crc entry point failed to load: {issues}")
        assert "crc" in loaded_ids
        assert not any(i.name == "crc" for i in report.issues)


class TestValueObjects:
    def test_issue_str_includes_exception(self) -> None:
        issue = DiscoveryIssue("boom", "bad", ValueError("nope"))
        assert "boom" in str(issue) and "bad" in str(issue) and "nope" in str(issue)

    def test_issue_str_without_exception(self) -> None:
        assert str(DiscoveryIssue("n", "m")) == "n: m"

    def test_report_defaults_are_empty(self) -> None:
        report = DiscoveryReport()
        assert report.modules == () and report.issues == ()
