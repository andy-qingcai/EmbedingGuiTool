"""Application-wide theme: one palette plus one compact stylesheet per scheme.

Pure presentation code (Qt only). A theme is applied to the process-wide
``QApplication``, so every widget - shell chrome and tool panes alike - follows
it without being rebuilt. The palette carries the semantic colours (window,
base, text, selection) that custom-painted widgets and explicit palettes read;
the stylesheet carries the shapes (spacing, radii, borders) that a palette
cannot express.

Deliberate limits:

- Self-painted surfaces (plot and PPK2 charts, the serial receive view) keep
  their white canvas: they are document-like and their ink is chosen for it.
  Only the surrounding shell turns dark.
- ``SYSTEM`` is resolved when a theme is applied; the window listens for
  ``colorSchemeChanged`` so a desktop switch is followed while it runs.

Persisted values are the enum values (``"light"``, ``"dark"``, ``"system"``);
anything else reads back as ``SYSTEM`` - the same default as a missing key.
"""

from __future__ import annotations

from collections.abc import Mapping
from enum import Enum
from string import Template

from PyQt6.QtCore import Qt
from PyQt6.QtGui import QColor, QGuiApplication, QPalette
from PyQt6.QtWidgets import QApplication, QWidget

#: Settings key holding the selected theme (values: see :class:`Theme`).
SETTING_THEME = "shell.theme"


class Theme(Enum):
    """Themes offered by the shell; values are what gets persisted."""

    LIGHT = "light"
    DARK = "dark"
    SYSTEM = "system"


#: Colour tokens per scheme. Edge colours feed the QPalette 3D roles; the rest
#: are referenced by name from the stylesheet template below.
_COLORS: dict[Theme, dict[str, str]] = {
    Theme.LIGHT: {
        "window": "#f6f7f9",
        "panel": "#ffffff",
        "base": "#ffffff",
        "alternate_base": "#f0f2f5",
        "text": "#1f2328",
        "muted_text": "#6e7781",
        "border": "#d8dee4",
        "border_strong": "#afb8c1",
        "accent": "#0969da",
        "accent_text": "#ffffff",
        "button": "#f6f8fa",
        "button_hover": "#eef1f4",
        "button_pressed": "#e3e7eb",
        "scrollbar": "#c9d1d9",
        "scrollbar_hover": "#afb8c1",
        "tooltip_bg": "#ffffff",
        "tooltip_text": "#1f2328",
        "edge_light": "#ffffff",
        "edge_midlight": "#eaeef2",
        "edge_dark": "#afb8c1",
        "edge_mid": "#d0d7de",
        "edge_shadow": "#8b949e",
    },
    Theme.DARK: {
        "window": "#1b1f24",
        "panel": "#22272e",
        "base": "#14181d",
        "alternate_base": "#1b1f24",
        "text": "#e6edf3",
        "muted_text": "#8b949e",
        "border": "#373e47",
        "border_strong": "#545d68",
        "accent": "#2f81f7",
        "accent_text": "#ffffff",
        "button": "#2d333b",
        "button_hover": "#373e47",
        "button_pressed": "#444c56",
        "scrollbar": "#49525c",
        "scrollbar_hover": "#5a646e",
        "tooltip_bg": "#2d333b",
        "tooltip_text": "#e6edf3",
        "edge_light": "#545d68",
        "edge_midlight": "#444c56",
        "edge_dark": "#010409",
        "edge_mid": "#373e47",
        "edge_shadow": "#010409",
    },
}

# One template for both schemes: only the tokens differ, so light and dark can
# never drift apart in spacing or shape. ``$token`` substitution (not
# ``str.format``) keeps QSS braces literal.
_STYLESHEET = Template(
    """
/* Surfaces ------------------------------------------------------------- */
QMainWindow, QDialog {
    background-color: $window;
    color: $text;
}
QDockWidget {
    color: $text;
}
QDockWidget::title {
    background-color: $panel;
    color: $text;
    padding: 5px 8px;
    border-bottom: 1px solid $border;
}
QMainWindow::separator {
    background-color: $border;
    width: 3px;
    height: 3px;
}
QMainWindow::separator:hover {
    background-color: $accent;
}

/* Toolbar -------------------------------------------------------------- */
QToolBar {
    background-color: $panel;
    border: none;
    border-bottom: 1px solid $border;
    padding: 3px 6px;
    spacing: 4px;
}
QToolBar::separator {
    background-color: $border;
    width: 1px;
    margin: 4px 5px;
}
QToolButton {
    background-color: transparent;
    color: $text;
    border: 1px solid transparent;
    border-radius: 5px;
    padding: 3px 6px;
}
QToolButton:hover {
    background-color: $button_hover;
    border-color: $border;
}
QToolButton:pressed, QToolButton:checked {
    background-color: $button_pressed;
}

/* Buttons -------------------------------------------------------------- */
QPushButton {
    background-color: $button;
    color: $text;
    border: 1px solid $border;
    border-radius: 6px;
    padding: 4px 12px;
    min-height: 20px;
}
QPushButton:hover {
    background-color: $button_hover;
    border-color: $border_strong;
}
QPushButton:pressed {
    background-color: $button_pressed;
}
QPushButton:checked {
    background-color: $accent;
    border-color: $accent;
    color: $accent_text;
}
QPushButton:default {
    border-color: $accent;
}
QPushButton:disabled {
    background-color: $window;
    border-color: $border;
    color: $muted_text;
}

/* Text inputs ---------------------------------------------------------- */
QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox {
    background-color: $base;
    color: $text;
    border: 1px solid $border;
    border-radius: 6px;
    padding: 3px 7px;
    min-height: 20px;
    selection-background-color: $accent;
    selection-color: $accent_text;
}
QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus {
    border-color: $accent;
}
QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QComboBox:disabled {
    background-color: $window;
    color: $muted_text;
}
QComboBox QAbstractItemView {
    background-color: $base;
    color: $text;
    border: 1px solid $border;
    selection-background-color: $accent;
    selection-color: $accent_text;
}

/* Tabs ----------------------------------------------------------------- */
QTabWidget::pane {
    background-color: $window;
    border: 1px solid $border;
    border-radius: 6px;
}
QTabBar::tab {
    background-color: transparent;
    color: $muted_text;
    border: 1px solid transparent;
    border-bottom: 2px solid transparent;
    border-top-left-radius: 6px;
    border-top-right-radius: 6px;
    padding: 5px 12px;
    margin-right: 2px;
}
QTabBar::tab:hover {
    background-color: $button_hover;
    color: $text;
}
QTabBar::tab:selected {
    background-color: $panel;
    color: $text;
    border-color: $border;
    border-bottom: 2px solid $accent;
}

/* Tables --------------------------------------------------------------- */
QTableWidget, QTableView {
    background-color: $base;
    alternate-background-color: $alternate_base;
    color: $text;
    gridline-color: $border;
    border: 1px solid $border;
    border-radius: 6px;
    selection-background-color: $accent;
    selection-color: $accent_text;
}
QHeaderView {
    background-color: $panel;
}
QHeaderView::section {
    background-color: $panel;
    color: $muted_text;
    border: none;
    border-right: 1px solid $border;
    border-bottom: 1px solid $border;
    padding: 4px 6px;
}
QHeaderView::section:last {
    border-right: none;
}
QTableCornerButton::section {
    background-color: $panel;
    border: none;
}

/* Lists and trees ------------------------------------------------------ */
QListWidget, QListView, QTreeWidget, QTreeView {
    background-color: $base;
    alternate-background-color: $alternate_base;
    color: $text;
    border: none;
    selection-background-color: $accent;
    selection-color: $accent_text;
}
QListWidget::item, QListView::item, QTreeView::item {
    padding: 5px 7px;
    border-radius: 4px;
}
QListWidget::item:hover, QListView::item:hover, QTreeView::item:hover {
    background-color: $button_hover;
}
QListWidget::item:selected, QListView::item:selected, QTreeView::item:selected {
    background-color: $accent;
    color: $accent_text;
}

/* Menus ---------------------------------------------------------------- */
QMenuBar {
    background-color: $panel;
    color: $text;
}
QMenuBar::item {
    background-color: transparent;
    padding: 4px 9px;
    border-radius: 4px;
}
QMenuBar::item:selected {
    background-color: $button_hover;
}
QMenuBar::item:pressed {
    background-color: $button_pressed;
}
QMenu {
    background-color: $panel;
    color: $text;
    border: 1px solid $border;
    border-radius: 6px;
    padding: 4px;
}
QMenu::item {
    padding: 5px 18px 5px 24px;
    border-radius: 4px;
}
QMenu::item:selected {
    background-color: $accent;
    color: $accent_text;
}
QMenu::item:disabled {
    color: $muted_text;
}
QMenu::separator {
    background-color: $border;
    height: 1px;
    margin: 4px 8px;
}

/* Status bar and tooltips ---------------------------------------------- */
QStatusBar {
    background-color: $panel;
    color: $muted_text;
    border-top: 1px solid $border;
}
QStatusBar::item {
    border: none;
}
QStatusBar QLabel {
    color: $muted_text;
    padding: 0 4px;
}
QToolTip {
    background-color: $tooltip_bg;
    color: $tooltip_text;
    border: 1px solid $border;
    border-radius: 4px;
    padding: 4px 7px;
}

/* Scrollbars ----------------------------------------------------------- */
QScrollBar:vertical {
    background-color: transparent;
    width: 10px;
    margin: 2px;
}
QScrollBar::handle:vertical {
    background-color: $scrollbar;
    min-height: 24px;
    border-radius: 3px;
}
QScrollBar:horizontal {
    background-color: transparent;
    height: 10px;
    margin: 2px;
}
QScrollBar::handle:horizontal {
    background-color: $scrollbar;
    min-width: 24px;
    border-radius: 3px;
}
QScrollBar::handle:hover {
    background-color: $scrollbar_hover;
}
QScrollBar::add-line, QScrollBar::sub-line {
    background-color: transparent;
    border: none;
    width: 0;
    height: 0;
}
QScrollBar::add-page, QScrollBar::sub-page {
    background-color: transparent;
}

/* Check boxes ---------------------------------------------------------- */
/* Text and spacing only: styling ::indicator replaces Fusion's drawing, and
   with it the check mark itself (a solid square says less than a tick). */
QCheckBox {
    color: $text;
    spacing: 6px;
}
QCheckBox:disabled {
    color: $muted_text;
}

/* Workbench chrome: activity bar, sidebar, editor tabs, bottom panel ------ */
QSplitter::handle {
    background-color: $border;
}
QSplitter::handle:hover {
    background-color: $accent;
}
QFrame[objectName="shell.activity_bar"] {
    background-color: $panel;
    border-right: 1px solid $border;
}
QFrame[objectName="shell.activity_bar"] QToolButton {
    background-color: transparent;
    color: $muted_text;
    border: 1px solid transparent;
    border-left: 3px solid transparent;
    border-radius: 6px;
    font-weight: 600;
    font-size: 9px;
    padding: 0;
}
QFrame[objectName="shell.activity_bar"] QToolButton:hover {
    background-color: $button_hover;
    color: $text;
}
QFrame[objectName="shell.activity_bar"] QToolButton:checked {
    background-color: $button_pressed;
    color: $accent;
    border-left-color: $accent;
}
QTabWidget[objectName="shell.toolbox"]::pane {
    background-color: $panel;
    border: none;
    border-right: 1px solid $border;
    border-radius: 0;
}
QTabWidget[objectName="shell.toolbox"] QTabBar::tab {
    background-color: transparent;
    border: none;
    border-bottom: 2px solid transparent;
    border-radius: 0;
    padding: 6px 10px;
}
QTabWidget[objectName="shell.toolbox"] QTabBar::tab:selected {
    background-color: $panel;
    border-bottom-color: $accent;
}
QTabWidget[objectName="shell.editor_tabs"]::pane,
QTabWidget[objectName="shell.editor_tabs_secondary"]::pane {
    background-color: $base;
    border: none;
    border-radius: 0;
}
QTabWidget[objectName="shell.editor_tabs"] QTabBar::tab,
QTabWidget[objectName="shell.editor_tabs_secondary"] QTabBar::tab {
    background-color: $window;
    color: $muted_text;
    border: none;
    border-right: 1px solid $border;
    border-bottom: 1px solid $border;
    border-radius: 0;
    padding: 7px 14px;
}
QTabWidget[objectName="shell.editor_tabs"] QTabBar::tab:selected,
QTabWidget[objectName="shell.editor_tabs_secondary"] QTabBar::tab:selected {
    background-color: $base;
    color: $text;
    border-top: 2px solid $accent;
    border-bottom-color: transparent;
}
QWidget[objectName="shell.bottom_panel"] {
    background-color: $panel;
    border-top: 1px solid $border;
}
QTabWidget[objectName="shell.panel_tabs"]::pane {
    background-color: $base;
    border: none;
    border-radius: 0;
}
QTabWidget[objectName="shell.panel_tabs"] QTabBar::tab {
    background-color: $panel;
    border: none;
    border-bottom: 2px solid transparent;
    border-radius: 0;
    padding: 5px 12px;
}
QTabWidget[objectName="shell.panel_tabs"] QTabBar::tab:selected {
    background-color: $base;
    border-bottom-color: $accent;
}
QWidget[objectName="shell.welcome"] {
    background-color: $base;
}
QToolButton#tabCloseButton {
    background-color: transparent;
    color: $muted_text;
    border: none;
    border-radius: 3px;
    font-size: 12px;
    padding: 0;
}
QToolButton#tabCloseButton:hover {
    background-color: $button_hover;
    color: $text;
}
"""
)


def theme_from_setting(value: object) -> Theme:
    """The theme a stored setting value means.

    Unknown values and wrong shapes (``None``, numbers, containers) read back as
    ``SYSTEM``: the same forgiving default as a key that was never written.
    """
    if isinstance(value, Theme):
        return value
    if isinstance(value, str):
        for theme in Theme:
            if value.strip().lower() == theme.value:
                return theme
    return Theme.SYSTEM


def theme_setting_value(theme: Theme) -> str:
    """The value to persist for ``theme`` (``Theme`` or a stored string)."""
    return theme_from_setting(theme).value


def _color_scheme() -> Qt.ColorScheme | None:
    """The desktop's preferred colour scheme, or ``None`` when it has none.

    Split out so tests can pin a scheme instead of depending on the machine's
    desktop setting (the offscreen platform reports ``Unknown``).
    """
    app = QGuiApplication.instance()
    if app is None:
        return None
    try:
        return app.styleHints().colorScheme()
    except (AttributeError, RuntimeError):  # Qt too old / no platform theme
        return None


def system_theme() -> Theme:
    """``DARK`` when the desktop prefers dark, ``LIGHT`` otherwise (fallback)."""
    return Theme.DARK if _color_scheme() == Qt.ColorScheme.Dark else Theme.LIGHT


def resolve_theme(theme: Theme) -> Theme:
    """The concrete scheme to paint: ``SYSTEM`` resolves, others pass through."""
    theme = theme_from_setting(theme)
    return system_theme() if theme is Theme.SYSTEM else theme


def apply_theme(app: QApplication, theme: Theme) -> Theme:
    """Apply ``theme`` to ``app``; returns the concrete scheme that was applied.

    The Fusion style is the one palette-driven style Qt ships: the native macOS
    style ignores most palette roles, so a dark shell would otherwise stay half
    light. Every widget is re-polished by Qt; no pane is rebuilt.

    The style is switched once. After the first stylesheet is installed
    ``app.style()`` is Qt's stylesheet wrapper and no longer reports the base
    style's name, so the marker property - not the style name - records it.
    """
    resolved = resolve_theme(theme)
    if not app.property("egtFusionStyle"):
        if app.style().objectName().lower() != "fusion":
            app.setStyle("Fusion")
        app.setProperty("egtFusionStyle", True)
    app.setPalette(_palette_for(resolved))
    app.setStyleSheet(_stylesheet_for(resolved))
    return resolved


def apply_theme_to_widget(widget: QWidget, theme: Theme) -> Theme:
    """Apply the palette process-wide and the stylesheet to ``widget`` only.

    The shell uses this instead of ``apply_theme(app, ...)``: a stylesheet on
    the QApplication outlives a destroyed window and its style animations can
    dangle (a Qt 6.12 crash seen when a themed window is followed by another
    one in the same process). A widget-level sheet inherits to every child and
    dies with the window.
    """
    resolved = resolve_theme(theme)
    app = QApplication.instance()
    if isinstance(app, QApplication):
        if app.style().objectName().lower() != "fusion":
            app.setStyle("Fusion")
        app.setPalette(_palette_for(resolved))
    widget.setStyleSheet(_stylesheet_for(resolved))
    return resolved


def _palette_for(theme: Theme) -> QPalette:
    colors = _COLORS[theme]
    role = QPalette.ColorRole
    palette = QPalette()
    for color_role, token in (
        (role.Window, "window"),
        (role.WindowText, "text"),
        (role.Base, "base"),
        (role.AlternateBase, "alternate_base"),
        (role.Text, "text"),
        (role.Button, "button"),
        (role.ButtonText, "text"),
        (role.BrightText, "accent_text"),
        (role.ToolTipBase, "tooltip_bg"),
        (role.ToolTipText, "tooltip_text"),
        (role.Highlight, "accent"),
        (role.HighlightedText, "accent_text"),
        (role.Link, "accent"),
        (role.LinkVisited, "accent"),
        (role.PlaceholderText, "muted_text"),
        (role.Light, "edge_light"),
        (role.Midlight, "edge_midlight"),
        (role.Dark, "edge_dark"),
        (role.Mid, "edge_mid"),
        (role.Shadow, "edge_shadow"),
    ):
        palette.setColor(color_role, QColor(colors[token]))

    disabled = QPalette.ColorGroup.Disabled
    for color_role in (role.WindowText, role.Text, role.ButtonText):
        palette.setColor(disabled, color_role, QColor(colors["muted_text"]))
    palette.setColor(disabled, role.Highlight, QColor(colors["border_strong"]))
    palette.setColor(disabled, role.HighlightedText, QColor(colors["muted_text"]))
    return palette


def _stylesheet_for(theme: Theme) -> str:
    colors: Mapping[str, str] = _COLORS[theme]
    return _STYLESHEET.substitute(colors).strip()


__all__ = [
    "SETTING_THEME",
    "Theme",
    "apply_theme",
    "apply_theme_to_widget",
    "resolve_theme",
    "system_theme",
    "theme_from_setting",
    "theme_setting_value",
]
