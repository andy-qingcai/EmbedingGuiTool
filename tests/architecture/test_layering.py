"""Executable layering rules.

The ingest -> process -> display separation and the DDD layering are not only
documented (docs/architecture.md): every ``import`` under ``src/egt`` is checked
here, so a shortcut taken in a hurry fails the build instead of rotting silently.

One test per rule; each rule reports every violating import at once.
"""

from __future__ import annotations

import ast
import sys
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path

import pytest

SRC_ROOT = Path(__file__).resolve().parents[2] / "src"
PACKAGE_ROOT = "egt"
LAYERS = ("domain", "application", "infrastructure", "presentation")

#: Tool contexts whose infrastructure may import pyserial: the ones that own a serial port.
PORT_OWNER_TOOLS = frozenset({"serial", "ppk2"})

# The platform's published language for tools (reachable from a tool's display
# layer only): the plugin contract, the settings service, ToolDescriptor and
# the reusable serial-endpoint dialog (UI only; it opens nothing and knows no
# tool).
PLATFORM_API_MODULES = frozenset(
    {
        "egt.platform.presentation.api",
        "egt.platform.application.settings",
        "egt.platform.domain.tools",
        "egt.platform.presentation.serial_endpoint_dialog",
    }
)
# The only application modules the serial display stage may import: the facade,
# its DTOs and the port error types the facade raises - never the runtime.
SERIAL_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.serial.application.facade",
        "egt.tools.serial.application.dtos",
        "egt.tools.serial.application.ports",
    }
)
# The same for the plot display: the facade, its DTOs and the port error types.
PLOT_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.plot.application.facade",
        "egt.tools.plot.application.dtos",
        "egt.tools.plot.application.ports",
    }
)
# The same for the PPK2 display. Its facade is the one place the pane asks for
# anything (states, measurements, the commands that touch the DUT's supply).
PPK2_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.ppk2.application.facade",
        "egt.tools.ppk2.application.dtos",
        "egt.tools.ppk2.application.ports",
    }
)
# The same for the heatmap display: it asks its facade for frames by index.
HEATMAP_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.heatmap.application.facade",
        "egt.tools.heatmap.application.dtos",
        "egt.tools.heatmap.application.ports",
    }
)
SOCKET_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.socket.application.facade",
        "egt.tools.socket.application.dtos",
        "egt.tools.socket.application.ports",
    }
)
FIRMWARE_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.firmware.application.facade",
        "egt.tools.firmware.application.dtos",
        "egt.tools.firmware.application.ports",
    }
)
RTT_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.rtt.application.facade",
        "egt.tools.rtt.application.dtos",
        "egt.tools.rtt.application.ports",
    }
)
HCI_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.hci.application.facade",
        "egt.tools.hci.application.dtos",
        "egt.tools.hci.application.ports",
    }
)
AUTOTEST_DISPLAY_APPLICATION_MODULES = frozenset(
    {
        "egt.tools.autotest.application.facade",
        "egt.tools.autotest.application.dtos",
        "egt.tools.autotest.application.ports",
    }
)
#: Tool contexts whose display may reach only the listed application modules.
DISPLAY_APPLICATION_MODULES = {
    "serial": SERIAL_DISPLAY_APPLICATION_MODULES,
    "ppk2": PPK2_DISPLAY_APPLICATION_MODULES,
    "plot": PLOT_DISPLAY_APPLICATION_MODULES,
    "heatmap": HEATMAP_DISPLAY_APPLICATION_MODULES,
    "socket": SOCKET_DISPLAY_APPLICATION_MODULES,
    "firmware": FIRMWARE_DISPLAY_APPLICATION_MODULES,
    "rtt": RTT_DISPLAY_APPLICATION_MODULES,
    "hci": HCI_DISPLAY_APPLICATION_MODULES,
    "autotest": AUTOTEST_DISPLAY_APPLICATION_MODULES,
}

#: Tools whose parsing, storing and drawing are standard-library work: such a
#: context takes no outside help but Qt, and its processing stage knows no other
#: tool (its adapters are the only bridge to one).
STANDARD_LIBRARY_TOOLS = frozenset(
    {"plot", "heatmap", "socket", "firmware", "rtt", "hci", "autotest"}
)


@dataclass(frozen=True, slots=True)
class Import:
    path: Path
    line: int
    importer: str  # dotted module name
    target: str  # dotted name of what is imported (member included, best effort)


@dataclass(frozen=True, slots=True)
class Location:
    """Where a module sits: what kind of thing, its bounded context and its layer."""

    kind: str  # "external", "egt", "shared", "app", "platform", "container", "tool", "plugin"
    context: str  # "shared", "app", "platform", "serial", "crc", "tools", "plugins", ...
    layer: str | None  # None for package roots (``__init__``) and non-layered packages


@dataclass(frozen=True, slots=True)
class Index:
    modules: dict[str, Location]  # module name -> location
    imports: tuple[tuple[Location, Import], ...]


def _module_name(path: Path) -> str:
    parts = path.relative_to(SRC_ROOT).with_suffix("").parts
    if parts[-1] == "__init__":
        parts = parts[:-1]
    return ".".join(parts)


def _iter_imports(path: Path, module: str) -> Iterator[Import]:
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    package = module.split(".") if path.name == "__init__.py" else module.split(".")[:-1]
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                yield Import(path, node.lineno, module, alias.name)
        elif isinstance(node, ast.ImportFrom):
            if node.level == 0:
                base = node.module or ""
            else:
                anchor = package if node.level == 1 else package[: -(node.level - 1)]
                base = ".".join([*anchor, *( [node.module] if node.module else [] )])
            for alias in node.names:
                target = f"{base}.{alias.name}" if base else alias.name
                yield Import(path, node.lineno, module, target)


def locate(module: str) -> Location:
    parts = module.split(".")
    if parts[0] != PACKAGE_ROOT:
        return Location("external", "external", None)
    if len(parts) == 1:
        return Location("egt", "egt", None)
    root = parts[1]
    if root == "__main__":  # the ``python -m egt`` launcher belongs to the composition root
        return Location("app", "app", None)
    if root in ("shared", "app"):
        return Location(root, root, None)
    if root == "tools" and len(parts) == 2:
        return Location("container", "tools", None)
    if root == "plugins" and len(parts) == 2:
        return Location("container", "plugins", None)
    if root == "platform":
        layer = parts[2] if len(parts) > 2 and parts[2] in LAYERS else None
        return Location("platform", "platform", layer)
    if root in ("tools", "plugins"):  # <root>.<context>.<layer>...
        layer = parts[3] if len(parts) > 3 and parts[3] in LAYERS else None
        return Location("tool" if root == "tools" else "plugin", parts[2], layer)
    return Location("external", root, None)


def _build_index() -> Index:
    modules: dict[str, Location] = {}
    imports: list[tuple[Location, Import]] = []
    for path in sorted((SRC_ROOT / PACKAGE_ROOT).rglob("*.py")):
        module = _module_name(path)
        location = locate(module)
        modules[module] = location
        imports.extend((location, imp) for imp in _iter_imports(path, module))
    return Index(modules, tuple(imports))


@pytest.fixture(scope="module")
def index() -> Index:
    return _build_index()


def _is_egt(target: str) -> bool:
    return target == PACKAGE_ROOT or target.startswith(PACKAGE_ROOT + ".")


def _is_stdlib(target: str) -> bool:
    return target.split(".")[0] in sys.stdlib_module_names


def _root(imp: Import) -> str:
    return imp.target.split(".")[0]


def _within(modules: frozenset[str], target: str) -> bool:
    """Whether ``target`` is one of ``modules`` or a member of one of them."""
    return any(target == name or target.startswith(name + ".") for name in modules)


def _describe(imp: Import) -> str:
    return f"{imp.path.relative_to(SRC_ROOT.parent)}:{imp.line}: {imp.target}"


def _assert_clean(violations: list[str], rule: str) -> None:
    assert not violations, f"{rule}\n" + "\n".join(f"  - {v}" for v in violations)


# Layers each importing layer may reach inside its own context (inward only).
_INNER_LAYERS = {
    "domain": ("domain",),
    "application": ("domain", "application"),
    "infrastructure": ("domain", "application", "infrastructure"),
    "presentation": ("domain", "application", "presentation"),
    None: LAYERS,  # a context's package __init__ may re-export its own layers
}


def import_allowed(importer: Location, imp: Import) -> bool:
    """The whole layering model in one predicate; the tests below are filtered views."""
    if not _is_egt(imp.target):
        root = _root(imp)
        if root == "PyQt6":
            return importer.layer == "presentation" or importer.kind == "app"
        if root == "serial":
            # Only a tool that owns a port touches pyserial. The plot tool reads
            # sessions through the serial facade and never opens one itself.
            return (
                importer.kind == "tool"
                and importer.context in PORT_OWNER_TOOLS
                and importer.layer == "infrastructure"
            )
        if root == "numpy":
            # Processing and display stay on the standard library (array, float):
            # a chart that quietly adopted numpy would drag it across the bridge.
            if importer.context in STANDARD_LIBRARY_TOOLS:
                return False
            return importer.kind == "tool" and importer.layer == "infrastructure"
        if _is_stdlib(imp.target):
            return True
        if importer.context in STANDARD_LIBRARY_TOOLS:
            # Parsing, storing and drawing are standard-library work: the context
            # takes no outside help but Qt (checked just above).
            return False
        # Other third-party libraries belong to the outward layers only.
        return importer.layer in ("infrastructure", "presentation") or importer.kind == "app"

    target = locate(imp.target)
    if importer.kind == "app":
        return True  # the composition root knows every concrete class
    if target.kind == "app":
        return False  # ...but nobody knows the composition root
    if target.kind == "shared":
        return True
    if importer.kind == "shared":
        return False  # the shared kernel depends on nothing of ours
    if target.context == importer.context and target.kind == importer.kind:
        if target.layer not in (None, *_INNER_LAYERS[importer.layer]):
            return False
        if target.layer == "application" and importer.layer == "presentation":
            # The display stage knows the facade, not the runtime behind it.
            published = DISPLAY_APPLICATION_MODULES.get(importer.context)
            if published is not None:
                return _within(published, imp.target)
        return True
    if target.kind == "platform":
        # Tools see the published plugin contract, and only from their display layer.
        return _within(PLATFORM_API_MODULES, imp.target) and importer.layer == "presentation"
    if importer.kind == "platform" or target.kind == "container":
        return False  # the platform knows no tools; container packages are opaque
    if importer.kind == "tool" and target.kind == "plugin":
        return False  # built-in tools never depend on plugins
    # Another tool/plugin: only its published language (domain + application)...
    if importer.context in STANDARD_LIBRARY_TOOLS and importer.layer in ("domain", "application"):
        # ...and the processing stage of such a tool not even that: it takes
        # bytes and returns rows or frames, and the adapters are the only bridge
        # to another tool.
        return False
    if importer.layer == "presentation" and importer.context in DISPLAY_APPLICATION_MODULES:
        # ...but a display bound to its own facade goes through that facade, always.
        return False
    return target.layer in ("domain", "application")


def _violations(index: Index, keep) -> list[str]:
    return [
        _describe(imp)
        for loc, imp in index.imports
        if keep(loc, imp) and not import_allowed(loc, imp)
    ]


def _with_target_context(loc: Location, imp: Import, contexts: tuple[str, ...]) -> bool:
    return _is_egt(imp.target) and locate(imp.target).context in contexts


# --------------------------------------------------------------------------- guards


def test_index_sees_the_real_code(index: Index) -> None:
    """Guard for the guard: every context must be present with all its layers."""
    layers_by_context: dict[str, set[str | None]] = {}
    for location in index.modules.values():
        layers_by_context.setdefault(location.context, set()).add(location.layer)
    assert set(layers_by_context) >= {
        "shared",
        "app",
        "platform",
        "serial",
        "ppk2",
        "plot",
        "heatmap",
        "socket",
        "firmware",
        "rtt",
        "hci",
        "autotest",
        "crc",
    }
    for context in (
        "platform",
        "serial",
        "ppk2",
        "plot",
        "heatmap",
        "socket",
        "firmware",
        "rtt",
        "hci",
        "autotest",
    ):
        assert set(LAYERS) <= layers_by_context[context], f"{context} lacks a layer"
    assert len(index.imports) > 150


def test_qt_lives_only_in_presentation_layers(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: _root(imp) == "PyQt6")
    _assert_clean(violations, "Qt (PyQt6) may only be imported by presentation layers")


def test_pyserial_lives_only_in_tool_infrastructure_layers(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: _root(imp) == "serial")
    _assert_clean(
        violations,
        "pyserial may only be imported by the infrastructure layer of a tool that "
        "owns a serial port (serial, ppk2)",
    )


def test_numpy_lives_only_in_tool_infrastructure_layers(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: _root(imp) == "numpy")
    _assert_clean(
        violations,
        "numpy may only be imported by the infrastructure layer of a tool (today: ppk2's "
        "npz capture); domain, application and presentation stay on the standard library",
    )


def _assert_no_third_party_but_qt(index: Index, context: str, what: str) -> None:
    violations = _violations(
        index,
        lambda loc, imp: loc.context == context
        and not _is_egt(imp.target)
        and not _is_stdlib(imp.target)
        and _root(imp) != "PyQt6",
    )
    _assert_clean(
        violations,
        f"the {context} context may import nothing third-party but PyQt6 "
        f"(no numpy, no pyserial): {what}",
    )


def test_plot_needs_no_third_party_library_but_qt(index: Index) -> None:
    """Parsing, storing and drawing are standard library work; Qt is the only outside help."""
    _assert_no_third_party_but_qt(
        index, "plot", "bytes go in on one side, QPainter draws on the other"
    )


def test_heatmap_needs_no_third_party_library_but_qt(index: Index) -> None:
    """Splitting frames, keeping their history and painting the grid: stdlib and Qt."""
    _assert_no_third_party_but_qt(
        index, "heatmap", "frames go in on one side, QPainter paints on the other"
    )


def test_domain_layers_are_pure_python(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: loc.layer == "domain")
    _assert_clean(
        violations,
        "domain layers may import only stdlib, the shared kernel and their own domain",
    )


def test_application_layers_do_not_depend_outward(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: loc.layer == "application")
    _assert_clean(
        violations,
        "application layers may import only stdlib, the shared kernel and their own "
        "domain/application (no Qt, no pyserial, no infrastructure, no presentation)",
    )


def test_infrastructure_layers_do_not_depend_on_presentation(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: loc.layer == "infrastructure")
    _assert_clean(
        violations,
        "infrastructure layers may import only stdlib, third-party libraries, the shared "
        "kernel and their own domain/application/infrastructure",
    )


def test_presentation_layers_never_import_infrastructure(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: loc.layer == "presentation")
    _assert_clean(
        violations,
        "presentation layers may import only Qt, stdlib, the shared kernel, the plugin "
        "contract and their own domain/application/presentation - never infrastructure",
    )


def _display_reaching_past_the_facade(index: Index, context: str) -> list[str]:
    return _violations(
        index,
        lambda loc, imp: loc == Location("tool", context, "presentation")
        and imp.target.startswith(f"egt.tools.{context}.application"),
    )


def test_serial_display_depends_only_on_the_facade(index: Index) -> None:
    """The display stage knows the SerialToolApi facade, not the runtime behind it."""
    violations = _display_reaching_past_the_facade(index, "serial")
    _assert_clean(
        violations,
        "the serial presentation may import only facade/dtos/ports from its application layer",
    )


def test_ppk2_display_depends_only_on_the_facade(index: Index) -> None:
    """The PPK2 display asks its facade, not the runtime behind it."""
    violations = _display_reaching_past_the_facade(index, "ppk2")
    _assert_clean(
        violations,
        "the ppk2 presentation may import only facade/dtos/ports from its application layer",
    )


def test_plot_display_depends_only_on_the_facade(index: Index) -> None:
    """The plot display knows the PlotApi facade, not the runtime behind it."""
    violations = _display_reaching_past_the_facade(index, "plot")
    _assert_clean(
        violations,
        "the plot presentation may import only facade/dtos/ports from its application layer",
    )


@pytest.mark.parametrize("context", ["socket", "firmware", "rtt", "hci", "autotest"])
def test_new_tool_display_depends_only_on_its_facade(index: Index, context: str) -> None:
    """The new tools' display layers know their facade, not the runtime behind it."""
    violations = _display_reaching_past_the_facade(index, context)
    _assert_clean(
        violations,
        f"the {context} presentation may import only facade/dtos/ports from its "
        "application layer",
    )


@pytest.mark.parametrize("context", ["socket", "firmware", "rtt", "hci", "autotest"])
def test_new_tools_need_no_third_party_library_but_qt(index: Index, context: str) -> None:
    _assert_no_third_party_but_qt(
        index, context, "parsing, protocol handling and drawing use stdlib + Qt"
    )


def test_plot_processing_knows_no_other_tool(index: Index) -> None:
    """Parsing, storing and the worker depend on nothing outside the plot and the kernel."""
    violations = _violations(
        index,
        lambda loc, imp: loc.context == "plot"
        and loc.layer in ("domain", "application")
        and _is_egt(imp.target)
        and locate(imp.target).context not in ("plot", "shared"),
    )
    _assert_clean(
        violations,
        "the plot domain/application may import only stdlib, the shared kernel and the plot "
        "itself: serial sessions and files arrive through the adapters",
    )


def test_heatmap_display_depends_only_on_the_facade(index: Index) -> None:
    """The heatmap display knows the HeatmapApi facade, not the runtime behind it."""
    violations = _display_reaching_past_the_facade(index, "heatmap")
    _assert_clean(
        violations,
        "the heatmap presentation may import only facade/dtos/ports from its application layer",
    )


def test_heatmap_processing_knows_no_other_tool(index: Index) -> None:
    """Splitting frames and keeping them depend on nothing outside the heatmap and the kernel."""
    violations = _violations(
        index,
        lambda loc, imp: loc.context == "heatmap"
        and loc.layer in ("domain", "application")
        and _is_egt(imp.target)
        and locate(imp.target).context not in ("heatmap", "shared"),
    )
    _assert_clean(
        violations,
        "the heatmap domain/application may import only stdlib, the shared kernel and the "
        "heatmap itself: serial sessions and files arrive through the adapters",
    )


def test_autotest_processing_knows_no_other_tool(index: Index) -> None:
    """Plan parsing, matching and the worker depend on the kernel and themselves only."""
    violations = _violations(
        index,
        lambda loc, imp: loc.context == "autotest"
        and loc.layer in ("domain", "application")
        and _is_egt(imp.target)
        and locate(imp.target).context not in ("autotest", "shared"),
    )
    _assert_clean(
        violations,
        "the autotest domain/application may import only stdlib, the shared kernel and "
        "the autotest itself: serial sessions arrive through the adapter",
    )


def test_context_boundaries(index: Index) -> None:
    violations = _violations(index, lambda loc, imp: True)
    _assert_clean(
        violations,
        "layering and context boundaries (see import_allowed): shared kernel depends on "
        "nothing; the platform knows no tools; tools/plugins reach another context only "
        "through its domain/application; only the composition root imports egt.app",
    )


def test_platform_is_tool_agnostic(index: Index) -> None:
    """Named subset of the context rule: the shell must stay generic."""
    violations = _violations(
        index,
        lambda loc, imp: loc.context == "platform"
        and _with_target_context(loc, imp, ("tools", "plugins", "app")),
    )
    _assert_clean(
        violations, "the platform context must not import tools, plugins or the composition root"
    )


@pytest.mark.parametrize(
    ("importer", "target", "allowed"),
    [
        # shared kernel: stdlib and itself only
        ("egt.shared.events", "egt.shared.errors", True),
        ("egt.shared.events", "egt.platform.domain.tools", False),
        ("egt.shared.events", "PyQt6.QtCore", False),
        ("egt.shared.events", "serial.Serial", False),
        ("egt.shared.events", "numpy", False),
        # platform: inward layers, never tools/plugins/app, no Qt below presentation
        ("egt.platform.presentation.shell", "egt.platform.application.registry", True),
        ("egt.platform.presentation.shell", "PyQt6.QtWidgets", True),
        # the shared endpoint dialog is platform UI (published to tools), not a tool
        ("egt.tools.plot.presentation.open_dialog",
         "egt.platform.presentation.serial_endpoint_dialog", True),
        ("egt.tools.heatmap.presentation.open_dialog",
         "egt.platform.presentation.serial_endpoint_dialog", True),
        ("egt.platform.presentation.serial_endpoint_dialog",
         "egt.tools.serial.application.facade", False),
        # the source vocabulary is stdlib-only: no Qt, no adapter's imports
        ("egt.shared.sources.file", "PyQt6.QtCore", False),
        ("egt.shared.sources.file", "egt.tools.serial.application.facade", False),
        ("egt.platform.presentation.shell", "egt.tools.serial.domain.config", False),
        ("egt.platform.application.registry", "egt.platform.presentation.api", False),
        ("egt.platform.application.registry", "PyQt6.QtWidgets", False),
        ("egt.platform.domain.tools", "egt.platform.application.settings", False),
        ("egt.platform", "egt.tools.serial", False),
        # serial domain / application: pure, inward
        ("egt.tools.serial.domain.config", "egt.shared.errors", True),
        ("egt.tools.serial.domain.config", "egt.tools.serial.application.dtos", False),
        ("egt.tools.serial.domain.config", "threading", True),
        ("egt.tools.serial.application.ports", "egt.tools.serial.domain.config", True),
        ("egt.tools.serial.application.ports", "egt.tools.serial.infrastructure.x", False),
        ("egt.tools.serial.application.ports", "egt.platform.presentation.api", False),
        ("egt.tools.serial.application.ports", "PyQt6.QtCore", False),
        ("egt.tools.serial.application.ports", "serial.Serial", False),
        # serial infrastructure: the only place pyserial is allowed
        ("egt.tools.serial.infrastructure.virtual", "serial.Serial", True),
        ("egt.tools.ppk2.infrastructure.gateway", "serial.Serial", True),
        # numpy: only a tool's infrastructure (the npz capture) - never domain,
        # application or presentation, which the documents promise and this table pins
        ("egt.tools.ppk2.infrastructure.npz_capture", "numpy", True),
        ("egt.tools.ppk2.domain.model", "numpy", False),
        ("egt.tools.ppk2.application.pipeline", "numpy", False),
        ("egt.tools.ppk2.presentation.chart", "numpy", False),
        ("egt.tools.plot.presentation.chart", "numpy", False),
        ("egt.tools.plot.application.pipeline", "numpy", False),
        ("egt.tools.plot.domain.store", "numpy", False),
        ("egt.tools.plot.infrastructure.file_source", "numpy", False),
        ("egt.tools.plot.infrastructure.file_source", "PyQt6.QtGui", False),
        ("egt.app.bootstrap", "numpy", False),
        ("egt.platform.presentation.shell", "numpy", False),
        ("egt.tools.ppk2.application.ports", "serial.Serial", False),
        ("egt.tools.serial.infrastructure.virtual", "egt.tools.serial.presentation.x", False),
        ("egt.tools.serial.infrastructure.virtual", "PyQt6.QtCore", False),
        # serial display: facade/dtos/ports only, plus Qt, the plugin contract, its domain
        ("egt.tools.serial.presentation.bridge", "PyQt6.QtCore", True),
        ("egt.tools.serial.presentation.bridge", "egt.tools.serial.application.facade", True),
        ("egt.tools.serial.presentation.bridge", "egt.tools.serial.application.dtos", True),
        ("egt.tools.serial.presentation.bridge", "egt.tools.serial.application.ports", True),
        ("egt.tools.serial.presentation.bridge", "egt.tools.serial.application.runtime", False),
        (
            "egt.tools.serial.presentation.bridge",
            "egt.tools.serial.application.runtime.SessionRunner",
            False,
        ),
        (
            "egt.tools.serial.presentation.bridge",
            "egt.tools.serial.application.facade.SerialToolApi",
            True,
        ),
        ("egt.tools.serial.presentation.bridge", "egt.tools.serial.domain.stream", True),
        (
            "egt.tools.serial.presentation.bridge",
            "egt.tools.serial.infrastructure.virtual",
            False,
        ),
        ("egt.tools.serial.presentation.bridge", "egt.platform.presentation.api", True),
        ("egt.tools.serial.presentation.module", "egt.platform.domain.tools.ToolDescriptor", True),
        ("egt.tools.serial.application.session_service", "egt.platform.domain.tools", False),
        ("egt.tools.serial.presentation.bridge", "egt.platform.application.settings", True),
        ("egt.tools.serial.presentation.bridge", "egt.platform.application.registry", False),
        ("egt.tools.serial.presentation.bridge", "egt.plugins.crc.domain.crc", False),
        ("egt.tools.serial", "egt.tools.serial.presentation.module", True),
        # ppk2 display: the same three modules, nothing behind the facade
        ("egt.tools.ppk2.presentation.view", "egt.tools.ppk2.application.facade", True),
        ("egt.tools.ppk2.presentation.bridge", "egt.tools.ppk2.application.dtos", True),
        ("egt.tools.ppk2.presentation.view", "egt.tools.ppk2.application.ports", True),
        ("egt.tools.ppk2.presentation.view", "egt.tools.ppk2.application.runtime", False),
        ("egt.tools.ppk2.presentation.bridge", "egt.tools.serial.application.facade", False),
        # plot display: facade/dtos/ports only, like the serial display; it reads
        # the serial tool through the plot facade and never further
        ("egt.tools.plot.presentation.view", "PyQt6.QtWidgets", True),
        ("egt.tools.plot.presentation.chart", "PyQt6.QtGui", True),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.application.facade", True),
        (
            "egt.tools.plot.presentation.view",
            "egt.tools.plot.application.facade.PlotApi",
            True,
        ),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.application.dtos", True),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.application.ports", True),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.domain.spec", True),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.application.runtime", False),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.application.service", False),
        ("egt.tools.plot.presentation.view", "egt.tools.plot.infrastructure.x", False),
        (
            "egt.tools.plot.presentation.view",
            "egt.tools.serial.application.facade",
            False,
        ),
        (
            "egt.tools.serial.presentation.bridge",
            "egt.tools.plot.application.facade",
            False,
        ),
        ("egt.tools.plot.presentation.view", "egt.tools.serial.presentation.bridge", False),
        ("egt.tools.plot.presentation.view", "egt.tools.serial.infrastructure.virtual", False),
        ("egt.tools.plot.presentation.view", "egt.platform.application.registry", False),
        # plot domain/application: the plot and the shared kernel, not one other context
        ("egt.tools.plot.application.pipeline", "egt.shared.clock", True),
        ("egt.tools.plot.domain.store", "egt.tools.plot.application.dtos", False),
        ("egt.tools.plot.application.runtime", "egt.tools.plot.domain.store", True),
        ("egt.tools.plot.application.runtime", "egt.tools.serial.domain.stream", False),
        ("egt.tools.plot.application.service", "egt.tools.serial.application.facade", False),
        ("egt.tools.plot.domain.parsing", "egt.tools.ppk2.domain.model", False),
        ("egt.tools.plot.application.runtime", "egt.platform.domain.tools", False),
        # plot infrastructure: the adapter is the one place that knows the serial facade
        (
            "egt.tools.plot.infrastructure.serial_source",
            "egt.tools.serial.application.facade",
            True,
        ),
        ("egt.tools.plot.infrastructure.serial_source", "egt.tools.serial.domain.stream", True),
        ("egt.tools.plot.infrastructure.serial_source", "egt.tools.serial.presentation.x", False),
        ("egt.tools.plot.infrastructure.serial_source", "egt.tools.serial.infrastructure.x", False),
        ("egt.tools.plot.infrastructure.serial_source", "PyQt6.QtCore", False),
        ("egt.tools.plot.infrastructure.serial_source", "serial.Serial", False),
        # heatmap: the same rules, for its own modules - and neither tool reaches the other
        ("egt.tools.heatmap.presentation.view", "egt.tools.heatmap.application.facade", True),
        ("egt.tools.heatmap.presentation.view", "egt.tools.heatmap.application.dtos", True),
        ("egt.tools.heatmap.presentation.grid", "egt.tools.heatmap.application.ports", True),
        ("egt.tools.heatmap.presentation.grid", "PyQt6.QtGui", True),
        ("egt.tools.heatmap.presentation.view", "egt.tools.heatmap.application.runtime", False),
        ("egt.tools.heatmap.presentation.grid", "numpy", False),
        ("egt.tools.heatmap.presentation.view", "egt.tools.plot.presentation.bridge", False),
        ("egt.tools.heatmap.presentation.view", "egt.tools.plot.application.facade", False),
        ("egt.tools.heatmap.application.runtime", "egt.tools.plot.domain.frame_decoder", False),
        ("egt.tools.heatmap.application.runtime", "egt.tools.serial.application.facade", False),
        ("egt.tools.heatmap.application.runtime", "egt.shared.clock", True),
        (
            "egt.tools.heatmap.infrastructure.serial_source",
            "egt.tools.serial.application.facade",
            True,
        ),
        ("egt.tools.heatmap.infrastructure.serial_source", "egt.tools.serial.domain.stream", True),
        (
            "egt.tools.heatmap.infrastructure.serial_source",
            "egt.tools.serial.infrastructure.x",
            False,
        ),
        ("egt.tools.heatmap.infrastructure.serial_source", "serial.Serial", False),
        ("egt.tools.heatmap.infrastructure.serial_source", "PyQt6.QtCore", False),
        ("egt.tools.plot.presentation.view", "egt.tools.heatmap.application.facade", False),
        # autotest: own facade from display, serial facade only in its adapter
        ("egt.tools.autotest.presentation.view", "egt.tools.autotest.application.facade", True),
        ("egt.tools.autotest.presentation.view", "egt.tools.autotest.application.dtos", True),
        ("egt.tools.autotest.presentation.view", "egt.tools.autotest.application.runtime", False),
        ("egt.tools.autotest.presentation.view", "egt.tools.serial.application.facade", False),
        (
            "egt.tools.autotest.infrastructure.serial_source",
            "egt.tools.serial.application.facade",
            True,
        ),
        ("egt.tools.autotest.application.runtime", "egt.tools.serial.application.facade", False),
        ("egt.tools.autotest.application.runtime", "egt.shared.clock", True),
        ("egt.tools.autotest.infrastructure.serial_source", "serial.Serial", False),
        ("egt.tools.autotest.presentation.view", "numpy", False),
        # plugins: shared kernel, plugin contract, other contexts' published language
        ("egt.plugins.crc.presentation.widget", "egt.shared.codecs", True),
        ("egt.plugins.crc.presentation.widget", "egt.platform.presentation.api", True),
        ("egt.plugins.crc.presentation.widget", "egt.platform.presentation.api.ToolModule", True),
        ("egt.plugins.crc.presentation.widget", "egt.platform.domain.tools.ToolDescriptor", True),
        ("egt.plugins.crc.presentation.widget", "egt.platform.domain.tools", True),
        ("egt.plugins.crc.presentation.widget", "egt.platform.application.registry", False),
        ("egt.plugins.crc.domain.crc", "egt.platform.domain.tools", False),
        ("egt.plugins.crc.presentation.widget", "egt.tools.serial.application.facade", True),
        (
            "egt.plugins.crc.presentation.widget",
            "egt.tools.serial.presentation.bridge",
            False,
        ),
        ("egt.plugins.crc.presentation.widget", "egt.plugins.other.domain.x", True),
        ("egt.plugins.crc.presentation.widget", "egt.plugins.crc.domain.crc", True),
        ("egt.plugins.crc.domain.crc", "PyQt6.QtCore", False),
        # composition root
        ("egt.app.bootstrap", "egt.tools.serial.infrastructure.virtual", True),
        ("egt.__main__", "egt.app.cli", True),
        ("egt.__main__", "egt.tools.serial.presentation.module", True),
        ("egt.tools.serial.presentation.module", "egt.__main__", False),
        ("egt.app.bootstrap", "egt.plugins.crc.presentation.module", True),
        ("egt.tools.serial.presentation.module", "egt.app.bootstrap", False),
    ],
)
def test_rule_examples(importer: str, target: str, allowed: bool) -> None:
    """The predicate itself is unit-tested on synthetic imports."""
    assert import_allowed(locate(importer), Import(Path("x.py"), 1, importer, target)) is allowed
