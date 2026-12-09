"""Ppk2ToolPane tests: hardware safety guards, state-driven controls, statistics."""

from __future__ import annotations

import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import ProbeErrorInfo, ProbeSnapshot, ProbeState
from egt.tools.ppk2.application.stats import RunningStats
from egt.tools.ppk2.domain.model import (
    ConfirmationRequired,
    InvalidSessionState,
    MeasurementMode,
    PowerStats,
)
from egt.tools.ppk2.presentation.view import Ppk2ToolPane
from tests.gui.ppk2.fake_api import (
    FakePpk2Api,
    make_batch,
    make_devices,
    make_snapshot,
)

pytestmark = pytest.mark.gui

PORT = "/dev/ttyFAKE-PPK2"


class RecordingConfirmer:
    """An injectable confirmer that records what it was asked and answers fixed."""

    def __init__(self, result: bool) -> None:
        self.result = result
        self.calls: list[tuple[str, str]] = []

    def __call__(self, title: str, message: str) -> bool:
        self.calls.append((title, message))
        return self.result


def make_pane(qtbot, api: FakePpk2Api, confirmer: RecordingConfirmer | None = None) -> Ppk2ToolPane:
    # A refresh now asks before it opens Nordic-looking ports; tests that click
    # it must not block on the production modal.
    pane = Ppk2ToolPane(api, confirmer=confirmer or RecordingConfirmer(True))
    qtbot.addWidget(pane)
    return pane


def connect_pane(
    api: FakePpk2Api,
    pane: Ppk2ToolPane,
    *,
    calibrated: bool = True,
    mode: MeasurementMode | None = MeasurementMode.AMPERE,
    source_mv: int | None = None,
) -> ProbeSnapshot:
    """Drive the api into CONNECTED (like the service would) and let the pane see it."""
    api.identity_calibrated = calibrated
    api.connect(PORT)
    if mode is not None:
        api.set_mode(mode)
    if source_mv is not None:
        api.set_source_voltage(source_mv)
    pane.apply_snapshot(api.snapshot())
    return api.snapshot()


@pytest.fixture
def api() -> FakePpk2Api:
    return FakePpk2Api()


class TestInitialState:
    def test_disconnected_pane_disables_device_configuration(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        assert pane.status_badge.text() == "● 未连接"
        for widget in (
            pane.mode_combo,
            pane.source_spin,
            pane.set_voltage_button,
            pane.dut_button,
            pane.vdd_spin,
            pane.spike_checkbox,
            pane.range_combo,
            pane.start_button,
            pane.stop_button,
            pane.disconnect_button,
        ):
            assert not widget.isEnabled()
        assert pane.connect_button.isEnabled()
        assert pane.refresh_button.isEnabled()
        assert not pane.uncal_label.isVisibleTo(pane)
        assert not pane.error_visible()

    def test_vdd_and_voltage_spins_cover_the_regulator_range(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        assert pane.source_spin.minimum() == 800
        assert pane.source_spin.maximum() == 5000
        assert pane.vdd_spin.minimum() == 800
        assert pane.vdd_spin.maximum() == 5000


class TestDeviceEnumeration:
    def test_refresh_runs_in_background_and_fills_the_combo(self, qtbot, api) -> None:
        api.devices = make_devices(PORT)
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        # waitUntil only accepts None/True/False callbacks: never return None
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        assert PORT in pane.device_combo.currentText()
        assert pane.refresh_button.isEnabled()

    def test_refresh_disables_the_button_while_enumerating(self, qtbot, api) -> None:
        api.devices = make_devices(PORT)
        api.list_devices_delay_s = 0.15
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        assert not pane.refresh_button.isEnabled()
        qtbot.waitUntil(lambda: pane.refresh_button.isEnabled(), timeout=5000)

    def test_refresh_with_no_devices_shows_a_hint(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: "未找到" in pane.device_combo.currentText(), timeout=5000)
        assert pane._selected_port() is None
        assert not pane.error_visible()

    def test_refresh_failure_shows_an_inline_error(self, qtbot, api) -> None:
        api.list_devices_error = RuntimeError("usb blew up")
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane.error_visible(), timeout=5000)
        assert "枚举设备失败" in pane.error_text()
        assert pane.refresh_button.isEnabled()

    def test_previous_selection_survives_a_refresh(self, qtbot, api) -> None:
        api.devices = make_devices(PORT)
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        assert pane._selected_port() == PORT

    def test_refresh_is_not_offered_while_measuring(self, qtbot, api) -> None:
        """Discovery runs on the sampling thread: offered mid-measurement it would
        stall the stream (lost samples) - and re-probe the very port in use."""
        api.devices = make_devices(PORT)
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        assert pane.refresh_button.isEnabled()
        api.start_measurement()
        pane.apply_snapshot(api.snapshot())
        assert not pane.refresh_button.isEnabled()

    def test_a_late_enumeration_result_does_not_re_offer_refresh_while_measuring(
        self, qtbot, api
    ) -> None:
        api.devices = make_devices(PORT)
        api.list_devices_delay_s = 0.15
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.refresh_button.click()  # enumeration leaves on its thread...
        api.start_measurement()  # ...and a measurement starts before it reports back
        pane.apply_snapshot(api.snapshot())
        qtbot.waitUntil(
            lambda: pane.device_combo.itemText(0) != "枚举中…", timeout=5000
        )  # waitUntil only accepts None/True/False callbacks
        assert not pane.refresh_button.isEnabled()  # the state wins, not the thread


class TestConnection:
    def test_connect_without_a_selected_device_shows_an_error(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        pane.connect_button.click()
        assert pane.error_visible()
        assert "选择" in pane.error_text()
        assert api.command_names("connect") == []

    def test_connect_records_the_command_and_the_snapshot_updates_the_badge(
        self, qtbot, api
    ) -> None:
        api.devices = make_devices(PORT)
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        pane.connect_button.click()
        assert api.command_names("connect") == [((PORT,), {})]
        pane.apply_snapshot(api.snapshot())
        assert pane.status_badge.text() == "● 已连接"
        assert pane.mode_combo.isEnabled()
        assert not pane.connect_button.isEnabled()
        assert pane.disconnect_button.isEnabled()

    def test_a_typed_port_is_what_gets_connected(self, qtbot, api) -> None:
        """A PPK2 the scan does not recognise must stay reachable: type its port."""
        pane = make_pane(qtbot, api)
        typed = "/dev/cu.usbmodemF4B3E4998B0F2"
        pane.device_combo.setEditText(typed)
        pane.connect_button.click()
        assert api.command_names("connect") == [((typed,), {})]

    def test_an_edited_entry_wins_over_its_stale_port(self, qtbot, api) -> None:
        api.devices = make_devices(PORT)
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        other = "/dev/cu.usbmodemOTHER"
        pane.device_combo.setEditText(other)  # the entry still carries PORT in its data
        assert pane._selected_port() == other  # what is typed is what gets opened
        pane.connect_button.click()
        assert api.command_names("connect") == [((other,), {})]

    def test_an_untouched_entry_connects_to_its_own_port(self, qtbot, api) -> None:
        api.devices = make_devices(PORT)
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        combo = pane.device_combo
        assert combo.currentText() == combo.itemText(combo.currentIndex())  # shown as its name
        pane.connect_button.click()
        assert api.command_names("connect") == [((PORT,), {})]

    def test_the_first_refresh_asks_before_opening_nordic_ports(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(False)
        pane = make_pane(qtbot, api, confirmer)
        scanned: list[int] = []

        def list_devices():
            scanned.append(1)
            return make_devices()

        api.list_devices = list_devices  # type: ignore[method-assign]
        pane.refresh_button.click()
        assert confirmer.calls, "the hardware side effect is confirmed first"
        title, message = confirmer.calls[0]
        assert "nRF52" in message and "0x19" in message and "DTR" in message
        assert scanned == []
        assert pane.refresh_button.isEnabled()
        assert "刷新" in title

    def test_refresh_consent_is_remembered_for_this_run(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(True)
        pane = make_pane(qtbot, api, confirmer)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane.refresh_button.isEnabled(), timeout=5000)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane.refresh_button.isEnabled(), timeout=5000)
        assert len(confirmer.calls) == 1  # one consent per pane, not per scan

    def test_a_typed_port_survives_a_refresh_that_does_not_list_it(self, qtbot, api) -> None:
        api.devices = []
        pane = make_pane(qtbot, api)
        typed = "/dev/ttyACM0"
        pane.device_combo.setEditText(typed)
        pane.refresh_button.click()
        qtbot.waitUntil(
            lambda: pane.refresh_button.isEnabled() and "未找到" in pane.device_combo.itemText(0),
            timeout=5000,
        )
        assert pane._selected_port() == typed

    def test_hint_items_and_whitespace_are_not_ports(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        assert pane._selected_port() is None  # the "未枚举" hint
        pane.device_combo.setEditText("   ")
        assert pane._selected_port() is None
        pane.device_combo.setEditText("")
        assert pane._selected_port() is None

    def test_synchronous_connect_failure_is_visible(self, qtbot, api) -> None:
        api.devices = make_devices(PORT)
        api.fail_next_command = InvalidSessionState("cannot happen now")
        pane = make_pane(qtbot, api)
        pane.refresh_button.click()
        qtbot.waitUntil(lambda: pane._selected_port() == PORT, timeout=5000)
        pane.connect_button.click()
        assert pane.error_visible()
        assert "连接失败" in pane.error_text()


class TestDutPowerGuard:
    def test_confirmer_refusal_blocks_the_power_on(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(False)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        pane.dut_button.click()
        assert api.command_names("set_dut_power") == []
        assert len(confirmer.calls) == 1
        title, message = confirmer.calls[0]
        assert title == "DUT 上电确认"
        assert PORT in message and "3300 mV" in message

    def test_confirmer_consent_passes_confirmed_true(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        pane.dut_button.click()
        assert api.command_names("set_dut_power") == [((True,), {"confirmed": True})]

    def test_powering_off_needs_no_confirmation(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        api.set_dut_power(True, confirmed=True)
        pane.apply_snapshot(api.snapshot())
        assert pane.dut_button.text() == "DUT 断电"
        pane.dut_button.click()
        assert api.command_names("set_dut_power")[-1] == ((False,), {"confirmed": False})
        assert confirmer.calls == []  # the button click never asked

    def test_confirmation_required_from_the_api_is_shown_verbatim(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        api.fail_next_command = ConfirmationRequired("DUT 上电属于硬件电源操作，需要先确认")
        pane.dut_button.click()
        assert pane.error_visible()
        assert "需要先确认" in pane.error_text()


class TestVoltageGuard:
    def test_changing_voltage_while_powered_requires_confirmation_false(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(False)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        api.set_dut_power(True, confirmed=True)
        pane.apply_snapshot(api.snapshot())
        pane.source_spin.setValue(4000)
        pane.set_voltage_button.click()
        # the refusal must not have produced another command beyond the setup one
        assert api.command_names("set_source_voltage") == [((3300,), {"confirmed": False})]
        _, message = confirmer.calls[0]
        assert "4000 mV" in message and PORT in message

    def test_changing_voltage_while_powered_with_consent(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        api.set_dut_power(True, confirmed=True)
        pane.apply_snapshot(api.snapshot())
        pane.source_spin.setValue(4000)
        pane.set_voltage_button.click()
        assert api.command_names("set_source_voltage")[-1] == ((4000,), {"confirmed": True})

    def test_changing_voltage_while_unpowered_needs_no_confirmation(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(False)  # would refuse, but is never asked
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, source_mv=3300)
        pane.source_spin.setValue(2500)
        pane.set_voltage_button.click()
        assert api.command_names("set_source_voltage")[-1] == ((2500,), {"confirmed": False})
        assert confirmer.calls == []


class TestConfigurationControls:
    def test_mode_change_reaches_the_api(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)  # setup already selected AMPERE through the api
        pane.mode_combo.setCurrentIndex(1)  # SOURCE
        assert api.command_names("set_mode")[-1] == ((MeasurementMode.SOURCE,), {})

    def test_mode_change_failure_reverts_the_selection(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        api.fail_next_command = InvalidSessionState("device refused")
        pane.mode_combo.setCurrentIndex(1)
        assert pane.error_visible()
        assert pane.mode_combo.currentData() is MeasurementMode.AMPERE

    def test_vdd_spi_value_reaches_the_api(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.vdd_spin.setValue(1800)
        assert api.command_names("set_vdd") == [((1800,), {})]

    def test_spike_filter_toggle_reaches_the_api(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.spike_checkbox.setChecked(False)
        assert api.command_names("set_spike_filtering") == [((False,), {})]

    def test_range_selection_reaches_the_api(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.range_combo.setCurrentIndex(3)  # 量程 2
        assert api.command_names("set_resistor_range") == [((2,), {})]
        pane.range_combo.setCurrentIndex(0)  # 自动
        assert api.command_names("set_resistor_range")[-1] == ((None,), {})


class TestMeasurement:
    def test_start_without_a_mode_shows_the_refusal(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane, mode=None)
        pane.start_button.click()
        assert pane.error_visible()
        assert "mode" in pane.error_text().lower()

    def test_streaming_snapshot_switches_start_and_stop(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        assert pane.start_button.isEnabled()
        assert not pane.stop_button.isEnabled()
        api.start_measurement()
        pane.apply_snapshot(api.snapshot())
        assert pane.status_badge.text() == "● 测量中"
        assert not pane.start_button.isEnabled()
        assert pane.stop_button.isEnabled()
        pane.stop_button.click()
        assert api.command_names("stop_measurement") == [((), {})]

    def test_error_snapshot_marks_badge_and_inline_label(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        error = ProbeErrorInfo(kind="device_lost", message="USB 被拔掉了", at_ns=0)
        api.emit_snapshot(make_snapshot(state=ProbeState.ERROR, port=PORT, error=error))
        pane.apply_snapshot(api.snapshot())
        assert "错误" in pane.status_badge.text()
        assert "USB 被拔掉了" in pane.status_badge.text()
        assert pane.error_visible()
        assert "USB 被拔掉了" in pane.error_text()

    def test_snapshot_syncs_controls_back(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane, source_mv=2700)
        assert pane.source_spin.value() == 2700
        assert pane.vdd_spin.value() == 5000
        assert pane.spike_checkbox.isChecked()
        api.set_vdd(1800)
        pane.apply_snapshot(api.snapshot())
        assert pane.vdd_spin.value() == 1800


class TestStatisticsAndWarnings:
    def test_stats_panel_shows_the_running_statistics(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        stats = PowerStats(
            n_samples=100_000,
            duration_s=1.0,
            mean_ua=1234.0,
            min_ua=10.0,
            max_ua=98_765.0,
            charge_uc=1234.0,
            energy_uj=12_340_000.0,
            missed_samples=1_500,
            measured_rate_hz=99_987.0,
        )
        api.emit_stats(make_snapshot(state=ProbeState.STREAMING, stats=stats))
        pane.apply_stats(api.snapshot())
        assert "100,000" in pane.samples_label.text()
        assert "1.00 s" in pane.duration_label.text()
        assert "1.23 mA" in pane.mean_label.text()
        assert "10 µA" in pane.min_label.text()
        assert "98.8 mA" in pane.max_label.text()
        assert "1.5%" in pane.missed_label.text()
        assert "99,987" in pane.rate_label.text()

    def test_a_measurement_with_no_valid_sample_shows_dashes_not_zeros(self, qtbot, api) -> None:
        """Every sample lost, so nothing was measured. "均值 0 µA" would read as a
        real zero current - and disagree with min/max, which show dashes."""
        running = RunningStats(ManualClock())
        running.add(make_batch(0, [float("nan")] * 1000, missed=1000))
        stats = running.snapshot()
        assert stats.n_samples == 1000 and stats.max_ua is None  # what processing reports
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        api.emit_stats(make_snapshot(state=ProbeState.STREAMING, stats=stats))
        pane.apply_stats(api.snapshot())
        for label in (pane.mean_label, pane.min_label, pane.max_label):
            assert label.text().endswith("–"), label.text()
        assert pane.charge_label.text() == "电量 –"
        assert pane.energy_label.text() == "能量 –"
        assert "1,000" in pane.samples_label.text()
        assert "100.0%" in pane.missed_label.text()  # the loss itself stays visible

    def test_before_the_first_sample_nothing_shows_as_a_measured_zero(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        api.emit_stats(make_snapshot(state=ProbeState.STREAMING, stats=PowerStats()))
        pane.apply_stats(api.snapshot())
        assert pane.mean_label.text() == "均值 –"
        assert pane.charge_label.text() == "电量 –"
        assert pane.energy_label.text() == "能量 –"

    def test_uncalibrated_device_shows_the_warning(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane, calibrated=False)
        assert pane.uncal_label.isVisibleTo(pane)
        assert "未校准" in pane.uncal_label.text()
        # The service refuses a second connect while connected: the user reconnects for real.
        api.disconnect()
        pane.apply_snapshot(api.snapshot())
        connect_pane(api, pane, calibrated=True)
        assert not pane.uncal_label.isVisibleTo(pane)

    def test_identityless_snapshot_hides_the_warning(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane, calibrated=False)
        assert pane.uncal_label.isVisibleTo(pane)
        pane.apply_snapshot(make_snapshot(state=ProbeState.CONNECTED, port=PORT, identity=None))
        assert not pane.uncal_label.isVisibleTo(pane)  # nothing is known: no warning either


class TestBatchesAndOverflow:
    def test_apply_batch_feeds_the_chart(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        assert not pane.chart.has_data
        pane.apply_batch(make_batch(0, [1.0, 2.0, 3.0]))
        assert pane.chart.has_data

    def test_a_restarted_measurement_clears_the_envelope_first(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.apply_batch(make_batch(0, [1.0] * 100))
        pane.apply_batch(make_batch(50_000, [2.0] * 100))
        pane.apply_batch(make_batch(0, [3.0] * 100))  # indices went back: new measurement
        assert pane.chart.has_data
        assert len(pane._envelope.buckets) == 2  # only the restarted data remains

    def test_overflow_notice_is_visible_and_counted(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.show_overflow(17)
        assert pane.notice_label.isVisibleTo(pane)
        assert "17" in pane.notice_label.text()
        assert "测量与落盘不受影响" in pane.notice_label.text()

    def test_disconnecting_while_powered_asks_whether_to_power_off_first(
        self, qtbot, api
    ) -> None:
        """Closing the port leaves the PPK2 powering the DUT: the user decides."""
        confirmer = RecordingConfirmer(result=True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, mode=MeasurementMode.SOURCE, source_mv=3000)
        api.set_dut_power(True, confirmed=True)
        pane.apply_snapshot(api.snapshot())

        pane.disconnect_button.click()

        assert len(confirmer.calls) == 1
        title, message = confirmer.calls[0]
        assert title == "断开连接确认"
        assert PORT in message and "3000 mV" in message and "不会切断" in message
        # "Yes" means: the power-off is requested first, the disconnect after it.
        assert [name for name, _args, _kw in api.commands[-2:]] == [
            "set_dut_power",
            "disconnect",
        ]
        assert api.command_names("set_dut_power")[-1] == ((False,), {"confirmed": False})

    def test_keeping_the_supply_disconnects_without_touching_power(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(result=False)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, mode=MeasurementMode.SOURCE, source_mv=3000)
        api.set_dut_power(True, confirmed=True)
        pane.apply_snapshot(api.snapshot())
        before = len(api.command_names("set_dut_power"))

        pane.disconnect_button.click()

        assert len(confirmer.calls) == 1
        assert len(api.command_names("set_dut_power")) == before  # no power command was sent
        assert api.command_names("disconnect") == [((), {})]

    def test_disconnecting_while_unpowered_asks_nothing(self, qtbot, api) -> None:
        confirmer = RecordingConfirmer(result=True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane)
        pane.disconnect_button.click()
        assert confirmer.calls == []
        assert api.command_names("disconnect") == [((), {})]

    def test_a_failing_power_off_stops_before_the_disconnect_and_says_why(
        self, qtbot, api
    ) -> None:
        """If the power-off cannot even be queued, do not go on and close."""
        confirmer = RecordingConfirmer(result=True)
        pane = make_pane(qtbot, api, confirmer)
        connect_pane(api, pane, mode=MeasurementMode.SOURCE, source_mv=3000)
        api.set_dut_power(True, confirmed=True)
        pane.apply_snapshot(api.snapshot())
        api.fail_next_command = InvalidSessionState("probe is gone")

        pane.disconnect_button.click()

        assert api.command_names("disconnect") == []  # still connected: the user can retry
        assert pane.error_visible() and "断开失败" in pane.error_text()

    def test_power_notice_follows_the_service_not_the_pane(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        assert not pane.power_notice_label.isVisibleTo(pane)

        def doubt(value: bool) -> None:
            api._update(dut_power_may_persist=value)  # noqa: SLF001 - test seam
            pane.apply_snapshot(api.snapshot())

        doubt(True)
        assert pane.power_notice_label.isVisibleTo(pane)
        assert "不会切断" in pane.power_notice_label.text()
        # It is not the overflow notice: that one clears, this one follows the service.
        pane.show_overflow(4)
        pane._on_start_clicked()  # hides the overflow notice, applies fresh snapshots
        assert not pane.notice_label.isVisibleTo(pane)
        assert pane.power_notice_label.isVisibleTo(pane)
        doubt(False)
        assert not pane.power_notice_label.isVisibleTo(pane)

    def test_overflow_resyncs_the_controls_from_the_service(self, qtbot, api) -> None:
        """The bridge may have dropped the ERROR snapshot; the pane heals from the api."""
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        assert pane.status_badge.text() == "● 已连接"
        # The service moved on but the pane has not been told (the event is "in" the bridge).
        api._update(  # noqa: SLF001 - test seam: move the service without notifying
            state=ProbeState.ERROR,
            error=ProbeErrorInfo("device_lost", "设备已断开", 0),
        )
        assert pane.status_badge.text() == "● 已连接"  # still the stale view
        pane.show_overflow(3)
        assert pane.status_badge.text().startswith("● 错误")
        assert "设备已断开" in pane.status_badge.text() or "设备已断开" in pane.error_text()

    def test_starting_a_measurement_hides_the_overflow_notice(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.show_overflow(5)
        pane._on_start_clicked()  # succeeds -> the notice clears
        assert not pane.notice_label.isVisibleTo(pane)
        assert api.command_names("start_measurement") == [((), {})]


class TestWindowAndChartControls:
    def test_window_combo_drives_the_chart(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.window_combo.setCurrentIndex(0)  # 1 s
        assert pane.chart.window_seconds == 1.0
        pane.window_combo.setCurrentIndex(3)  # 全部
        assert pane.chart.window_seconds is None

    def test_log_checkbox_drives_the_chart(self, qtbot, api) -> None:
        pane = make_pane(qtbot, api)
        connect_pane(api, pane)
        pane.log_checkbox.setChecked(True)
        assert pane.chart.log_scale
        pane.log_checkbox.setChecked(False)
        assert not pane.chart.log_scale
