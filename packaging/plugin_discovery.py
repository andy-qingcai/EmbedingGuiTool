"""Which ``egt.tools`` entry points are installed at build time.

A frozen build cannot install plugins later, so every plugin distribution
that is installed now is collected into the bundle: its metadata (the entry
point definition) and its module (a hidden import - nothing imports it
statically). This is the build-time half of the plugin strategy; the runtime
half is simply that a frozen app has no installer.

Pure stdlib, so the default test suite can exercise it without PyInstaller.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Protocol


class _EntryPoint(Protocol):
    value: str
    dist: object  # importlib.metadata.Distribution | None


@dataclass(frozen=True)
class PluginTarget:
    """One installed tool plugin: the distribution to copy metadata for, its module."""

    distribution: str
    module: str


def installed_plugin_targets(entry_points=None) -> tuple[PluginTarget, ...]:  # noqa: ANN001
    """Every ``egt.tools`` entry point, one target per (distribution, module).

    The entry point's value is ``package.module:attribute``; only the module
    part matters to a bundler. An entry point without distribution metadata is
    attributed to ``egt`` (the built-in plugin table).
    """
    if entry_points is None:
        from importlib.metadata import entry_points as discover

        entry_points = discover(group="egt.tools")
    targets: dict[tuple[str, str], PluginTarget] = {}
    for entry_point in entry_points:
        module = str(getattr(entry_point, "value", "")).split(":", 1)[0].strip()
        if not module:
            continue
        dist = getattr(entry_point, "dist", None)
        name = str(getattr(dist, "name", "") or "egt")
        targets[(name, module)] = PluginTarget(name, module)
    return tuple(sorted(targets.values(), key=lambda target: (target.distribution, target.module)))
