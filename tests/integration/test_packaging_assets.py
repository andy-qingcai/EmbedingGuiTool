"""The packaging assets stay wired together (the build itself is a script, not a test).

Building the frozen app takes a minute and needs the optional PyInstaller
dependency, so it is not part of the offline suite; ``scripts/smoke_binary.py``
is its check. These fast tests only protect the wiring: the entry point, the
spec's metadata collection and hidden import, the build/smoke scripts and the
optional dependency declaration.
"""

from __future__ import annotations

import importlib.util
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def load_script(name: str):
    path = ROOT / "scripts" / f"{name}.py"
    spec = importlib.util.spec_from_file_location(f"egt_script_{name}", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_the_frozen_entry_point_uses_the_real_cli() -> None:
    from egt.app import cli

    path = ROOT / "packaging" / "egt_entry.py"
    spec = importlib.util.spec_from_file_location("egt_frozen_entry", path)
    assert spec is not None and spec.loader is not None
    entry = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(entry)
    assert entry.main is cli.main


def test_the_spec_collects_the_entry_point_metadata_and_the_crc_plugin() -> None:
    spec = (ROOT / "packaging" / "EGT.spec").read_text(encoding="utf-8")
    assert 'copy_metadata("egt")' in spec  # entry points travel with the bundle
    assert "egt.plugins.crc.module" in spec  # dynamically imported: a hidden import
    assert "BUNDLE(" in spec and "COLLECT(" in spec


def test_the_build_script_targets_the_spec_and_cleans_its_artifacts() -> None:
    build = load_script("build_binary")
    assert build.SPEC == ROOT / "packaging" / "EGT.spec"
    assert build.DIST == ROOT / "dist"
    source = (ROOT / "scripts" / "build_binary.py").read_text(encoding="utf-8")
    assert "EGT.app" in source and "PyInstaller" in source


def test_the_smoke_script_finds_the_platform_artifact() -> None:
    smoke = load_script("smoke_binary")
    binary = smoke.binary_path()
    assert binary.parent.name == "MacOS" or binary.name in {"EGT", "EGT.exe"}


def test_pyinstaller_is_an_optional_packaging_dependency_only() -> None:
    text = (ROOT / "pyproject.toml").read_text(encoding="utf-8")
    assert "[project.optional-dependencies]" in text
    packaging = text.split("packaging = [", 1)[1].split("]", 1)[0]
    assert "pyinstaller" in packaging.lower()
    runtime = text.split("[project.optional-dependencies]", 1)[0]
    assert "pyinstaller" not in runtime.lower()  # not shipped with the app
