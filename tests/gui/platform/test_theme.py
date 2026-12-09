"""GUI tests for the shell theme: resolution, palette, menu, persistence.

The tests pin the colour scheme instead of reading the developer's desktop, and
restore the process-wide palette/stylesheet afterwards: the theme belongs to the
``QApplication``, so an unrestored test would tint every later GUI test.
"""

from __future__ import annotations

from pathlib import Path

import pytest
from PyQt6.QtCore import Qt
from PyQt6.QtGui import QPalette
from PyQt6.QtWidgets import QDockWidget

from egt.platform.application.registry import ToolRegistry
from egt.platform.application.settings import SettingsService
from egt.platform.presentation import theme as theme_module
from egt.platform.presentation.main_window import MainWindow
from egt.platform.presentation.theme import (
    SETTING_THEME,
    Theme,
    apply_theme,
    resolve_theme,
    system_theme,
    theme_from_setting,
    theme_setting_value,
)
from egt.shared.events import EventBus
from tests.support.settings_store import CountingStore

from .fake_tool import FakeTool

pytestmark = pytest.mark.gui

_KEY_ROLES = (
    QPalette.ColorRole.Window,
    QPalette.ColorRole.Base,
    QPalette.ColorRole.Text,
)


@pytest.fixture()
def app(qapp):
    """The QApplication, with its palette/stylesheet put back after each test."""
    palette = qapp.palette()
    stylesheet = qapp.styleSheet()
    style_name = qapp.style().objectName()
    yield qapp
    if qapp.style().objectName() != style_name:
        qapp.setStyle(style_name)
    qapp.setPalette(palette)
    qapp.setStyleSheet(stylesheet)


@pytest.fixture()
def make_window(qtbot, tmp_path: Path):
    """Window factory with an optional settings service (defaults to no disk)."""

    def _make(
        *tools: FakeTool,
        settings: SettingsService | None = None,
    ) -> MainWindow:
        registry = ToolRegistry()
        for tool in tools:
            registry.register(tool)
        window = MainWindow(
            registry,
            settings or SettingsService(),
            EventBus(),
            workspace_dir=tmp_path,
        )
        qtbot.addWidget(window)
        return window

    return _make


def _key_colors(app) -> dict[QPalette.ColorRole, object]:
    return {role: app.palette().color(role) for role in _KEY_ROLES}


class TestThemeValues:
    def test_enum_values_are_the_persisted_strings(self) -> None:
        assert Theme.LIGHT.value == "light"
        assert Theme.DARK.value == "dark"
        assert Theme.SYSTEM.value == "system"
        assert SETTING_THEME == "shell.theme"


class TestThemeFromSetting:
    @pytest.mark.parametrize(
        ("value", "expected"),
        [
            ("light", Theme.LIGHT),
            ("dark", Theme.DARK),
            ("system", Theme.SYSTEM),
            ("  DARK  ", Theme.DARK),
            (Theme.LIGHT, Theme.LIGHT),
        ],
    )
    def test_known_values_map_to_their_theme(self, value, expected) -> None:
        assert theme_from_setting(value) is expected

    @pytest.mark.parametrize(
        "value",
        [None, "", "   ", "neon", 0, 3.5, True, ["dark"], {"theme": "dark"}],
    )
    def test_unknown_values_fall_back_to_system(self, value) -> None:
        # Documented choice: a broken setting behaves like a missing one.
        assert theme_from_setting(value) is Theme.SYSTEM

    def test_setting_value_roundtrip(self) -> None:
        for theme in Theme:
            assert theme_from_setting(theme_setting_value(theme)) is theme


class TestResolveTheme:
    @pytest.mark.parametrize("theme", [Theme.LIGHT, Theme.DARK])
    def test_explicit_themes_pass_through(self, theme) -> None:
        assert resolve_theme(theme) is theme

    def test_system_resolves_to_dark_when_the_desktop_prefers_it(
        self, monkeypatch
    ) -> None:
        monkeypatch.setattr(theme_module, "_color_scheme", lambda: Qt.ColorScheme.Dark)
        assert resolve_theme(Theme.SYSTEM) is Theme.DARK

    @pytest.mark.parametrize(
        "scheme", [Qt.ColorScheme.Light, Qt.ColorScheme.Unknown, None]
    )
    def test_system_resolves_to_light_otherwise(self, monkeypatch, scheme) -> None:
        monkeypatch.setattr(theme_module, "_color_scheme", lambda: scheme)
        assert resolve_theme(Theme.SYSTEM) is Theme.LIGHT
        assert system_theme() is Theme.LIGHT


class TestApplyTheme:
    def test_dark_and_light_palettes_differ_and_both_ship_a_stylesheet(self, app) -> None:
        apply_theme(app, Theme.LIGHT)
        light = _key_colors(app)
        assert app.styleSheet().strip()

        apply_theme(app, Theme.DARK)
        dark = _key_colors(app)
        assert app.styleSheet().strip()
        assert all(light[role] != dark[role] for role in _KEY_ROLES)
        # The dark scheme is actually dark, not just "different".
        assert dark[QPalette.ColorRole.Window].lightness() < 100

    def test_apply_returns_the_resolved_scheme(self, app, monkeypatch) -> None:
        monkeypatch.setattr(theme_module, "_color_scheme", lambda: Qt.ColorScheme.Dark)
        assert apply_theme(app, Theme.SYSTEM) is Theme.DARK
        assert app.palette().color(QPalette.ColorRole.Base).lightness() < 100

    def test_applying_light_after_dark_restores_the_light_colours(self, app) -> None:
        apply_theme(app, Theme.LIGHT)
        light = _key_colors(app)
        apply_theme(app, Theme.DARK)
        assert apply_theme(app, Theme.LIGHT) is Theme.LIGHT
        assert _key_colors(app) == light


class TestWindowConstruction:
    def test_a_fresh_window_selects_system(self, app, make_window) -> None:
        window = make_window()
        assert window.theme() is Theme.SYSTEM
        assert window._theme_actions[Theme.SYSTEM].isChecked()

    def test_an_unknown_stored_theme_reads_back_as_system(self, app, make_window) -> None:
        store = CountingStore({SETTING_THEME: "neon"})
        window = make_window(settings=SettingsService(store=store))
        assert window.theme() is Theme.SYSTEM
        assert window._theme_actions[Theme.SYSTEM].isChecked()

    def test_a_stored_dark_theme_is_applied_at_construction(self, app, make_window) -> None:
        store = CountingStore({SETTING_THEME: "dark"})
        window = make_window(settings=SettingsService(store=store))
        assert window.theme() is Theme.DARK
        assert window._theme_actions[Theme.DARK].isChecked()
        assert app.palette().color(QPalette.ColorRole.Window).lightness() < 100
        assert app.styleSheet().strip()

    def test_construction_never_writes_settings(self, app, make_window) -> None:
        store = CountingStore({SETTING_THEME: "dark"})
        make_window(settings=SettingsService(store=store))
        assert store.saves == 0
        assert store.data == {SETTING_THEME: "dark"}

    def test_construction_does_not_need_a_writable_store(self, app, make_window) -> None:
        store = CountingStore(refuse=True)
        window = make_window(settings=SettingsService(store=store))  # must not raise
        assert window.theme() is Theme.SYSTEM
        assert store.saves == 0


class TestThemeSwitching:
    def test_switching_to_dark_applies_and_persists(self, app, make_window) -> None:
        store = CountingStore()
        window = make_window(settings=SettingsService(store=store))
        before = _key_colors(app)

        window.set_theme(Theme.DARK)

        assert window.theme() is Theme.DARK
        assert store.saves == 1
        assert store.data[SETTING_THEME] == "dark"
        after = _key_colors(app)
        assert all(before[role] != after[role] for role in _KEY_ROLES)
        assert app.styleSheet().strip()
        assert window._theme_actions[Theme.DARK].isChecked()
        assert not window._theme_actions[Theme.LIGHT].isChecked()

    def test_menu_actions_are_exclusive_and_checked_state_follows_the_theme(
        self, app, make_window
    ) -> None:
        window = make_window()
        group = window._theme_group
        assert group.isExclusive()
        assert [action.text() for action in group.actions()] == [
            "浅色",
            "深色",
            "跟随系统",
        ]
        assert all(action.isCheckable() for action in group.actions())

        for theme in Theme:
            window.set_theme(theme)
            checked = [
                candidate
                for candidate, action in window._theme_actions.items()
                if action.isChecked()
            ]
            assert checked == [theme]

    def test_triggering_a_menu_action_switches_the_theme(self, app, make_window) -> None:
        store = CountingStore()
        window = make_window(settings=SettingsService(store=store))
        window._theme_actions[Theme.DARK].trigger()
        assert window.theme() is Theme.DARK
        assert store.data[SETTING_THEME] == "dark"

    def test_switching_keeps_existing_panes(self, app, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        dock = window.findChild(QDockWidget, "alpha.pane0")
        assert dock is not None

        window.set_theme(Theme.DARK)

        assert window.pane_exists("alpha.pane0")
        assert window.findChild(QDockWidget, "alpha.pane0") is dock
        assert window.active_tools() == ("alpha",)
        # The existing pane follows the new palette; it was not rebuilt.
        assert dock.palette().color(QPalette.ColorRole.WindowText) == app.palette().color(
            QPalette.ColorRole.WindowText
        )


class TestPersistenceFailure:
    def test_a_refused_write_is_reported_not_raised(self, app, make_window) -> None:
        store = CountingStore(refuse=True)
        window = make_window(settings=SettingsService(store=store))

        window.set_theme(Theme.DARK)  # must not raise

        assert window.theme() is Theme.DARK  # the visible change still happens
        assert app.palette().color(QPalette.ColorRole.Window).lightness() < 100
        assert "无法保存主题设置" in window.statusBar().currentMessage()
        assert "read-only file system" in window.log_panel().text()


class TestSystemFollowing:
    def test_follow_system_repaints_when_the_desktop_flips(
        self, app, monkeypatch, make_window
    ) -> None:
        window = make_window()  # no stored theme -> SYSTEM
        assert window.theme() is Theme.SYSTEM

        monkeypatch.setattr(theme_module, "_color_scheme", lambda: Qt.ColorScheme.Dark)
        window._on_system_color_scheme_changed(Qt.ColorScheme.Dark)

        assert window.theme() is Theme.SYSTEM
        assert app.palette().color(QPalette.ColorRole.Window).lightness() < 100

    def test_an_explicit_choice_is_not_overridden_by_the_desktop(
        self, app, monkeypatch, make_window
    ) -> None:
        window = make_window()
        window.set_theme(Theme.LIGHT)

        monkeypatch.setattr(theme_module, "_color_scheme", lambda: Qt.ColorScheme.Dark)
        window._on_system_color_scheme_changed(Qt.ColorScheme.Dark)

        assert window.theme() is Theme.LIGHT
        assert app.palette().color(QPalette.ColorRole.Window).lightness() > 100
