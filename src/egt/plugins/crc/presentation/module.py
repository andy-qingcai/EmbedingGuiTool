"""Tool module of the CRC calculator: the plugin's entry into the workbench.

This is the only piece a host sees; it wires the platform contract
(``ToolModule``) to the Qt widget. The entry point declared in
``pyproject.toml`` re-exports this class via ``egt.plugins.crc.module``.
"""

from __future__ import annotations

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PaneHandle, PaneSpec, ToolHost, ToolModule
from egt.plugins.crc.presentation.widget import CrcWidget

_PANE_ID = "crc.main"
_PANE_TITLE = "CRC 计算"

_DESCRIPTOR = ToolDescriptor(
    id="crc",
    name="CRC 计算",
    description="常用 CRC 校验值计算（CRC-8/16/32）",
)


class CrcToolModule(ToolModule):
    """Minimal example tool: one dockable CRC calculator pane.

    The constructor takes no arguments because entry points instantiate tool
    modules without arguments. ``activate`` docks the pane; ``deactivate`` is
    idempotent and releases all references.
    """

    def __init__(self) -> None:
        self._host: ToolHost | None = None
        self._pane_handle: PaneHandle | None = None

    @property
    def descriptor(self) -> ToolDescriptor:
        return _DESCRIPTOR

    def activate(self, host: ToolHost) -> None:
        self._host = host
        self._pane_handle = host.add_pane(
            PaneSpec(
                widget=CrcWidget(),
                title=_PANE_TITLE,
                pane_id=_PANE_ID,
                area=PaneArea.RIGHT,
            )
        )

    def deactivate(self) -> None:
        # The shell normally removes the pane itself (deactivate fires when the
        # last pane closes); only clean up if the pane is somehow still docked,
        # e.g. on the app-exit path. Safe to call any number of times.
        if self._host is not None and self._host.has_pane(_PANE_ID):
            self._host.remove_pane(_PANE_ID)
        self._host = None
        self._pane_handle = None
