"""The packaging assets stay wired together (the build itself is a script, not a test).

Building the frozen app takes a minute and needs the optional PyInstaller
dependency, so it is not part of the offline suite; ``scripts/smoke_binary.py``
is its check. These fast tests only protect the wiring: the entry point, the
spec's metadata collection and hidden import, the build/smoke scripts and the
optional dependency declaration.
"""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def load_script(name: str):
    path = ROOT / "scripts" / f"{name}.py"
    spec = importlib.util.spec_from_file_location(f"egt_script_{name}", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def load_entry():
    path = ROOT / "packaging" / "egt_entry.py"
    spec = importlib.util.spec_from_file_location("egt_frozen_entry", path)
    assert spec is not None and spec.loader is not None
    entry = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(entry)
    return entry


def test_the_frozen_entry_point_uses_the_real_cli() -> None:
    from egt.app import cli

    assert load_entry().main is cli.main


def test_a_windowed_build_gets_std_streams_where_python_has_none(monkeypatch) -> None:
    # PyInstaller's console=False on Windows starts with sys.stdout / stderr
    # set to None; ``--version`` and the startup error path write to them.
    entry = load_entry()
    monkeypatch.setattr(sys, "stdout", None)
    monkeypatch.setattr(sys, "stderr", None)
    entry.ensure_std_streams()
    assert sys.stdout is not None and sys.stderr is not None
    sys.stdout.write("")  # the null device accepts writes
    sys.stderr.write("")


def test_the_spec_collects_entry_point_metadata_and_hidden_imports() -> None:
    spec = (ROOT / "packaging" / "EGT.spec").read_text(encoding="utf-8")
    assert "installed_plugin_targets()" in spec  # every entry point at build time
    assert "copy_metadata(target.distribution)" in spec  # its entry-point table travels
    assert "hiddenimports.append(target.module)" in spec  # its module is imported dynamically
    assert "BUNDLE(" in spec and "COLLECT(" in spec


def test_the_build_script_targets_the_spec_and_cleans_its_artifacts() -> None:
    build = load_script("build_binary")
    assert build.SPEC == ROOT / "packaging" / "EGT.spec"
    assert build.DIST == ROOT / "dist"
    source = (ROOT / "scripts" / "build_binary.py").read_text(encoding="utf-8")
    assert "EGT.app" in source and "PyInstaller" in source
    assert "rmtree" in source  # a stale artifact cannot be shipped by accident


def test_the_smoke_script_finds_the_platform_artifact(tmp_path, monkeypatch) -> None:
    smoke = load_script("smoke_binary")
    monkeypatch.setattr(smoke, "ROOT", tmp_path)
    dist = tmp_path / "dist"
    if sys.platform == "darwin":
        binary = dist / "EGT.app" / "Contents" / "MacOS" / "EGT"
        binary.parent.mkdir(parents=True)
        binary.write_text("")
        assert smoke.binary_path() == binary
    else:
        binary = dist / "EGT" / ("EGT.exe" if sys.platform == "win32" else "EGT")
        binary.parent.mkdir(parents=True)
        binary.write_text("")
        assert smoke.binary_path() == binary


def test_the_smoke_script_does_not_assume_a_console() -> None:
    # A windowed Windows build prints nowhere: the version check accepts empty
    # output, and the crc check reads the log file instead of stderr.
    source = (ROOT / "scripts" / "smoke_binary.py").read_text(encoding="utf-8")
    assert '(version.stdout or version.stderr or "")' in source
    assert '"EGT_MOCK": "1"' in source
    assert "已激活工具 crc" in source


def test_pyinstaller_is_an_optional_packaging_dependency_only() -> None:
    text = (ROOT / "pyproject.toml").read_text(encoding="utf-8")
    assert "[project.optional-dependencies]" in text
    packaging = text.split("packaging = [", 1)[1].split("]", 1)[0]
    assert "pyinstaller" in packaging.lower()
    runtime = text.split("[project.optional-dependencies]", 1)[0]
    assert "pyinstaller" not in runtime.lower()  # not shipped with the app


def test_installed_entry_points_become_plugin_targets() -> None:
    import importlib.util

    path = ROOT / "packaging" / "plugin_discovery.py"
    spec = importlib.util.spec_from_file_location("plugin_discovery", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    import sys

    sys.modules[spec.name] = module  # dataclasses look the module up while decorating
    spec.loader.exec_module(module)

    class Dist:
        name = "acme-egt"

    class EntryPoint:
        value = "acme_tool.module:AcmeTool"
        dist = Dist()

    class Bare:
        value = "solo.module:Tool"
        dist = None

    targets = module.installed_plugin_targets([EntryPoint(), EntryPoint(), Bare()])
    assert [(t.distribution, t.module) for t in targets] == [
        ("acme-egt", "acme_tool.module"),
        ("egt", "solo.module"),
    ]


def test_the_ci_workflow_covers_tests_and_frozen_builds_on_the_three_platforms() -> None:
    workflow = (ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
    assert "ubuntu-latest" in workflow and "windows-latest" in workflow
    assert "macos-14" in workflow
    assert "scripts/build_binary.py" in workflow and "scripts/smoke_binary.py" in workflow
    assert "python -m pytest -q" in workflow
    assert "package:" in workflow and "needs: test" in workflow
