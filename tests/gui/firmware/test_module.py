"""FirmwareToolModule tests: activation, bridge delivery, teardown."""

from __future__ import annotations

import threading

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent

from egt.platform.presentation.api import PaneArea, PanePlacement
from egt.tools.firmware.presentation.module import PANE_ID, PANE_TITLE, FirmwareToolModule
from egt.tools.firmware.presentation.view import FirmwarePane
from tests.gui.firmware.conftest import keep
from tests.gui.firmware.fake_api import FakeFirmwareApi, elf_snapshot
from tests.gui.firmware.fake_host import FakeToolHost

pytestmark = pytest.mark.gui


def activate(api: FakeFirmwareApi, host: FakeToolHost) -> FirmwareToolModule:
    module = FirmwareToolModule(api)
    module.activate(host)
    keep(module)
    return module


def flush_deletes() -> None:
    QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)


class TestDescriptor:
    def test_identity(self) -> None:
        descriptor = FirmwareToolModule().descriptor
        assert descriptor.id == "firmware"
        assert descriptor.name == "固件分析"
        assert "ELF" in descriptor.description
        assert "map" in descriptor.description.lower()


class TestActivation:
    def test_activate_docks_one_tab_in_the_top_strip(self) -> None:
        host = FakeToolHost()
        module = activate(FakeFirmwareApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.TOP
        assert spec.placement is PanePlacement.TAB
        assert isinstance(spec.widget, FirmwarePane)
        assert module.pane is spec.widget

    def test_activate_subscribes_the_bridge(self) -> None:
        api = FakeFirmwareApi()
        module = activate(api, FakeToolHost())
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert api.listeners == (module.bridge,)

    def test_the_current_snapshot_is_shown_on_activation(self) -> None:
        api = FakeFirmwareApi(elf_snapshot())
        module = activate(api, FakeToolHost())
        assert module.pane is not None
        assert module.pane.source_label.text().startswith("ELF：")
        assert module.pane.symbol_table.rowCount() == 5

    def test_events_from_a_worker_thread_reach_the_pane(self, qtbot) -> None:
        api = FakeFirmwareApi()
        module = activate(api, FakeToolHost())
        pane = module.pane
        assert pane is not None

        snapshot = elf_snapshot("/tmp/other.elf")
        thread = threading.Thread(target=lambda: api.emit(snapshot))
        thread.start()
        thread.join(3.0)
        assert not thread.is_alive()
        qtbot.waitUntil(
            lambda: pane.source_label.text() == "ELF：/tmp/other.elf", timeout=3000
        )
        assert pane.symbol_table.rowCount() == 5

    def test_a_failed_activation_takes_down_what_it_started(self, monkeypatch) -> None:
        import egt.tools.firmware.presentation.module as module_module

        class BrokenPane:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                raise RuntimeError("pane cannot be built")

        monkeypatch.setattr(module_module, "FirmwarePane", BrokenPane)
        api = FakeFirmwareApi()
        module = FirmwareToolModule(api)
        with pytest.raises(RuntimeError, match="pane cannot be built"):
            module.activate(FakeToolHost())
        assert api.listener_count() == 0
        assert api.shutdown_called is True
        assert module.pane is None and module.bridge is None


class TestDeactivation:
    def test_deactivate_unsubscribes_and_shuts_the_service_down(self) -> None:
        api = FakeFirmwareApi()
        host = FakeToolHost()
        module = activate(api, host)
        module.deactivate()
        assert api.listener_count() == 0
        assert api.shutdown_called is True
        assert module.pane is None
        assert module.bridge is None
        flush_deletes()

    def test_deactivate_is_idempotent(self) -> None:
        api = FakeFirmwareApi()
        module = activate(api, FakeToolHost())
        module.deactivate()
        module.deactivate()
        assert api.shutdown_args == [3.0]

    def test_a_second_activate_after_deactivate(self) -> None:
        # The module drops the injected (now shut down) api; a second activation
        # builds the tool's own service instead.
        module = FirmwareToolModule(FakeFirmwareApi())
        module.activate(FakeToolHost())
        module.deactivate()
        module.activate(FakeToolHost())
        try:
            assert module.pane is not None
            assert module.bridge is not None
        finally:
            module.deactivate()
