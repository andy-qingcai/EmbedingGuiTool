"""Filesystem-location tests: where settings and captured data land on each platform."""

from __future__ import annotations

import logging
from datetime import datetime
from pathlib import Path

import pytest

from egt.shared import paths
from egt.shared.logging_setup import setup_logging


class TestUserDirs:
    @pytest.mark.parametrize(
        ("platform", "config", "data"),
        [
            ("darwin", "Library/Application Support/EGT", "Library/Application Support/EGT"),
            ("linux", ".config/egt", ".local/share/egt"),
            ("win32", "AppData/Roaming/EGT", "AppData/Local/EGT"),
        ],
    )
    def test_platform_layout(
        self, monkeypatch: pytest.MonkeyPatch, platform: str, config: str, data: str
    ) -> None:
        monkeypatch.setattr(paths.sys, "platform", platform)
        monkeypatch.setattr(paths.os, "environ", {})
        home = Path.home()
        assert paths.user_config_dir() == home / config
        assert paths.user_data_dir() == home / data

    def test_xdg_variables_are_honoured(self, monkeypatch: pytest.MonkeyPatch) -> None:
        monkeypatch.setattr(paths.sys, "platform", "linux")
        monkeypatch.setattr(
            paths.os, "environ", {"XDG_CONFIG_HOME": "/x/config", "XDG_DATA_HOME": "/x/data"}
        )
        assert paths.user_config_dir() == Path("/x/config") / paths.APP_NAME.lower()
        assert paths.user_data_dir() == Path("/x/data") / paths.APP_NAME.lower()


class TestWorkspace:
    def test_env_variable_wins(self) -> None:
        assert paths.resolve_workspace_dir({"EGT_WORKSPACE": " /tmp/w "}) == Path("/tmp/w")

    def test_writable_cwd_is_used_by_default(
        self, monkeypatch: pytest.MonkeyPatch, tmp_path: Path
    ) -> None:
        monkeypatch.chdir(tmp_path)
        assert paths.resolve_workspace_dir({}) == tmp_path

    def test_unwritable_cwd_falls_back_home(self, monkeypatch: pytest.MonkeyPatch) -> None:
        monkeypatch.setattr(paths.Path, "cwd", classmethod(lambda cls: Path("/nonexistent/dir")))
        assert paths.resolve_workspace_dir({}) == Path.home() / "egt_workspace"


class TestSessionsDir:
    def test_slug_is_sortable(self) -> None:
        slug = paths.timestamp_slug(datetime(2026, 1, 2, 3, 4, 5))
        assert slug == "20260102_030405"
        assert len(slug) == 15

    def test_run_dir_is_nested_under_sessions(self) -> None:
        run_dir = paths.run_sessions_dir(Path("/ws"), "serial", datetime(2026, 12, 8, 22, 15, 7))
        assert run_dir.parent == Path("/ws/sessions")
        assert run_dir.name == "serial_20261208_221507"


def test_setup_logging_replaces_handlers_and_sets_level() -> None:
    root = logging.getLogger()
    before = list(root.handlers)
    try:
        setup_logging(logging.DEBUG)
        assert [h for h in root.handlers if h not in before] and len(root.handlers) == 1
        assert root.level == logging.DEBUG
        root.handlers[0].flush()
    finally:
        for h in list(root.handlers):
            root.removeHandler(h)
        for h in before:
            root.addHandler(h)
