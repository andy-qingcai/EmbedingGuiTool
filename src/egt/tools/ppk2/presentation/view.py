"""Display stage, segment 4: the PPK2 pane - controls, chart, statistics.

Everything that changes device behaviour goes through the injected
:class:`Ppk2Api` facade; this widget holds no probe logic of its own and never
touches infrastructure. Hardware-power actions (DUT power on, changing the
source voltage while the DUT is powered) go through the injectable
``confirmer`` callback first - the default opens a modal question, tests
inject a stub. The device RESET command is deliberately not offered.

Failures raised by ``api.*`` are shown verbatim in Chinese in an inline red
label; nothing is swallowed, and no modal dialog ever reports an error.
"""

from __future__ import annotations

import threading
from collections.abc import Callable

from PyQt6.QtCore import pyqtSignal
from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import (
    QCheckBox,
    QComboBox,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QMessageBox,
    QPushButton,
    QSpinBox,
    QVBoxLayout,
    QWidget,
)

from egt.tools.ppk2.application.dtos import ProbeInfo, ProbeSnapshot, ProbeState, SampleBatch
from egt.tools.ppk2.application.facade import Ppk2Api
from egt.tools.ppk2.domain.model import (
    VDD_MAX_MV,
    VDD_MIN_MV,
    MeasurementMode,
    PowerStats,
)
from egt.tools.ppk2.presentation.chart import PowerChart, format_current_ua
from egt.tools.ppk2.presentation.envelope import EnvelopeBuffer

Confirmer = Callable[[str, str], bool]

_STATE_BADGES = {
    "disconnected": "● 未连接",
    "connecting": "● 连接中…",
    "connected": "● 已连接",
    "streaming": "● 测量中",
    "error": "● 错误",
}
_STATE_COLORS = {
    "disconnected": "#6e7781",
    "connecting": "#9a6700",
    "connected": "#1a7f37",
    "streaming": "#0969da",
    "error": "#cf222e",
}

_RANGE_AUTO = None  # combo userData for "自动"


def default_confirmer(title: str, message: str) -> bool:
    """The production confirmation: a modal question (never used in tests)."""
    answer = QMessageBox.question(
        None,
        title,
        message,
        QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
        QMessageBox.StandardButton.No,
    )
    return answer == QMessageBox.StandardButton.Yes


class Ppk2ToolPane(QWidget):
    """The dockable pane for one PPK2 probe."""

    # internal: device enumeration runs on a worker thread and lands here
    _devices_ready = pyqtSignal(object)
    _devices_failed = pyqtSignal(str)

    def __init__(
        self,
        api: Ppk2Api,
        *,
        confirmer: Confirmer | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._confirmer: Confirmer = confirmer or default_confirmer
        self._snapshot: ProbeSnapshot | None = None
        self._last_selected_port: str | None = None
        self._enumerating = False  # an enumeration thread is out; its report re-enables refresh
        self._refresh_confirmed = False  # the first scan of this pane asks first
        self._envelope = EnvelopeBuffer()

        self._build_ui()
        self._devices_ready.connect(self._on_devices_ready)
        self._devices_failed.connect(self._on_devices_failed)
        self._apply_snapshot_controls(make_disconnected_snapshot())

    # ---- UI construction --------------------------------------------------------

    def _build_ui(self) -> None:
        # -- row 0: device + connection --------------------------------------
        self.status_badge = QLabel()
        self.device_label = QLabel("未连接设备")
        self.device_combo = QComboBox()
        # Editable so that a PPK2 the scan did not recognise (nothing it
        # announced itself by) stays reachable by typing its port: opening a
        # port the user typed is their explicit choice, unlike a scan.
        self.device_combo.setEditable(True)
        self.device_combo.setInsertPolicy(QComboBox.InsertPolicy.NoInsert)
        self.device_combo.lineEdit().setPlaceholderText("选择设备，或手动输入端口")
        self.device_combo.addItem("未枚举", None)
        self.refresh_button = QPushButton("刷新")
        self.refresh_button.setToolTip(
            "扫描会打开每个“看起来是 Nordic 设备”的串口（含 nRF52 DK 等开发板），"
            "翻转 DTR 并写入一个 0x19 字节；不会自动连接 PPK2"
        )
        self.refresh_button.clicked.connect(self._on_refresh_clicked)
        self.connect_button = QPushButton("连接")
        self.connect_button.clicked.connect(self._on_connect_clicked)
        self.disconnect_button = QPushButton("断开")
        self.disconnect_button.clicked.connect(self._on_disconnect_clicked)

        row0 = QHBoxLayout()
        row0.addWidget(self.status_badge)
        row0.addWidget(self.device_label)
        row0.addStretch(1)
        row0.addWidget(self.device_combo, 1)
        row0.addWidget(self.refresh_button)
        row0.addWidget(self.connect_button)
        row0.addWidget(self.disconnect_button)

        # -- row 1: configuration ---------------------------------------------
        self.mode_combo = QComboBox()
        for mode in MeasurementMode:
            self.mode_combo.addItem(mode.label, mode)
        self.mode_combo.currentIndexChanged.connect(self._on_mode_changed)

        self.source_spin = QSpinBox()
        self.source_spin.setRange(VDD_MIN_MV, VDD_MAX_MV)
        self.source_spin.setValue(3300)
        self.source_spin.setSuffix(" mV")
        self.source_spin.setToolTip("源表 (SOURCE) 模式的稳压器输出电压")
        self.set_voltage_button = QPushButton("设置电压")
        self.set_voltage_button.clicked.connect(self._on_set_voltage_clicked)

        self.dut_button = QPushButton("DUT 上电")
        self.dut_button.clicked.connect(self._on_dut_power_clicked)

        vdd_label = QLabel("VDD")
        self.vdd_spin = QSpinBox()
        self.vdd_spin.setRange(VDD_MIN_MV, VDD_MAX_MV)
        self.vdd_spin.setValue(5000)
        self.vdd_spin.setSuffix(" mV")
        self.vdd_spin.setToolTip("VDD 估计值：电流表模式下参与功率换算")
        self.vdd_spin.valueChanged.connect(self._on_vdd_changed)

        row1 = QHBoxLayout()
        row1.addWidget(QLabel("模式"))
        row1.addWidget(self.mode_combo)
        row1.addWidget(self.source_spin)
        row1.addWidget(self.set_voltage_button)
        row1.addWidget(self.dut_button)
        row1.addWidget(vdd_label)
        row1.addWidget(self.vdd_spin)

        # -- row 2: measurement options -----------------------------------------
        self.spike_checkbox = QCheckBox("尖峰滤波")
        self.spike_checkbox.setChecked(True)
        self.spike_checkbox.toggled.connect(self._on_spike_toggled)

        self.range_combo = QComboBox()
        self.range_combo.addItem("量程：自动", _RANGE_AUTO)
        for value in range(5):
            self.range_combo.addItem(f"量程 {value}", value)
        self.range_combo.currentIndexChanged.connect(self._on_range_changed)

        self.start_button = QPushButton("开始测量")
        self.start_button.clicked.connect(self._on_start_clicked)
        self.stop_button = QPushButton("停止测量")
        self.stop_button.clicked.connect(self._on_stop_clicked)

        row2 = QHBoxLayout()
        row2.addWidget(self.spike_checkbox)
        row2.addWidget(self.range_combo)
        row2.addStretch(1)
        row2.addWidget(self.start_button)
        row2.addWidget(self.stop_button)

        # -- middle: chart + display options --------------------------------------
        self.chart = PowerChart()
        self.chart.set_envelope(self._envelope)

        self.window_combo = QComboBox()
        self.window_combo.addItem("时间窗 1 s", 1.0)
        self.window_combo.addItem("时间窗 5 s", 5.0)
        self.window_combo.addItem("时间窗 30 s", 30.0)
        self.window_combo.addItem("时间窗 全部", None)
        self.window_combo.setCurrentIndex(1)
        self.window_combo.currentIndexChanged.connect(self._on_window_changed)

        self.log_checkbox = QCheckBox("对数轴")
        self.log_checkbox.toggled.connect(self.chart.set_log_scale)

        chart_row = QHBoxLayout()
        chart_row.addWidget(self.window_combo)
        chart_row.addWidget(self.log_checkbox)
        chart_row.addStretch(1)

        # -- bottom: statistics -----------------------------------------------------
        self.samples_label = QLabel("样本 0")
        self.duration_label = QLabel("时长 0.00 s")
        self.mean_label = QLabel("均值 –")
        self.min_label = QLabel("最小 –")
        self.max_label = QLabel("最大 –")
        self.charge_label = QLabel("电量 0 µC")
        self.energy_label = QLabel("能量 0 µJ")
        self.missed_label = QLabel("丢样 0（0.0%）")
        self.rate_label = QLabel("实测采样率 –")
        self.capture_label = QLabel("落盘：开始测量后自动保存")
        self.capture_label.setToolTip("每次测量自动写入工作区 sessions 目录（npz）")

        stats_grid = QGridLayout()
        stats_grid.addWidget(self.samples_label, 0, 0)
        stats_grid.addWidget(self.duration_label, 0, 1)
        stats_grid.addWidget(self.mean_label, 0, 2)
        stats_grid.addWidget(self.min_label, 0, 3)
        stats_grid.addWidget(self.max_label, 0, 4)
        stats_grid.addWidget(self.charge_label, 1, 0)
        stats_grid.addWidget(self.energy_label, 1, 1)
        stats_grid.addWidget(self.missed_label, 1, 2)
        stats_grid.addWidget(self.rate_label, 1, 3)
        stats_grid.addWidget(self.capture_label, 1, 4)

        self.uncal_label = QLabel("⚠ 设备未校准，读数按出厂缺省系数换算")
        self.uncal_label.setWordWrap(True)
        palette = self.uncal_label.palette()
        palette.setColor(QPalette.ColorRole.WindowText, QColor("#9a6700"))
        self.uncal_label.setPalette(palette)
        self.uncal_label.hide()

        self.notice_label = QLabel()
        self.notice_label.setWordWrap(True)
        notice_palette = self.notice_label.palette()
        notice_palette.setColor(QPalette.ColorRole.WindowText, QColor("#9a6700"))
        self.notice_label.setPalette(notice_palette)
        self.notice_label.hide()

        # Independent of the overflow notice: it must stay up until a power
        # command is known to have reached the probe, whatever else happens.
        self.power_notice_label = QLabel(
            "⚠ 无法确认被测设备已断电：断开连接不会切断 PPK2 的供电。"
            "需要断电请重新连接后操作。"
        )
        self.power_notice_label.setWordWrap(True)
        power_palette = self.power_notice_label.palette()
        power_palette.setColor(QPalette.ColorRole.WindowText, QColor("#cf222e"))
        self.power_notice_label.setPalette(power_palette)
        self.power_notice_label.hide()

        self.error_label = QLabel()
        self.error_label.setWordWrap(True)
        self.error_label.hide()

        layout = QVBoxLayout(self)
        layout.addLayout(row0)
        layout.addLayout(row1)
        layout.addLayout(row2)
        layout.addWidget(self.chart, 1)
        layout.addLayout(chart_row)
        layout.addLayout(stats_grid)
        layout.addWidget(self.uncal_label)
        layout.addWidget(self.power_notice_label)
        layout.addWidget(self.notice_label)
        layout.addWidget(self.error_label)

    # ---- data in (called by the module's bridge dispatch) ---------------------------

    def apply_batch(self, batch: SampleBatch) -> None:
        """Fold one sample batch into the chart envelope (GUI thread)."""
        if (
            len(batch)
            and self._envelope.latest_index >= 0
            and batch.start_index < self._envelope.latest_index + 1
        ):
            self._envelope.clear()  # the measurement restarted its index space
        self._envelope.append(batch)
        self.chart.refresh()

    def apply_snapshot(self, snapshot: ProbeSnapshot) -> None:
        """Refresh every state-derived control from ``snapshot``."""
        self._snapshot = snapshot
        self._apply_snapshot_controls(snapshot)

    def apply_stats(self, snapshot: ProbeSnapshot) -> None:
        """Refresh the statistics panel (a stats-only snapshot push)."""
        self._snapshot = snapshot
        self._apply_stats_values(snapshot.stats)
        if snapshot.capture_path is not None:
            self.capture_label.setText(f"已保存：{snapshot.capture_path.name}")
            self.capture_label.setToolTip(str(snapshot.capture_path))

    # ---- snapshot -> controls ------------------------------------------------------

    def _apply_snapshot_controls(self, snapshot: ProbeSnapshot) -> None:
        state = snapshot.state
        connected = state.is_connected
        badge_text = _STATE_BADGES.get(state.value, state.value)
        if state.value == "error" and snapshot.error is not None:
            badge_text = f"{badge_text}：{snapshot.error.message}"
        self.status_badge.setText(badge_text)
        self.status_badge.setToolTip(
            f"错误类型：{snapshot.error.kind}" if snapshot.error is not None else ""
        )
        color = QColor(_STATE_COLORS.get(state.value, "#6e7781"))
        palette = self.status_badge.palette()
        palette.setColor(QPalette.ColorRole.WindowText, color)
        self.status_badge.setPalette(palette)

        self.device_label.setText(self._device_text(snapshot))

        self._sync_combo(self.mode_combo, snapshot.mode)
        self._sync_combo(self.range_combo, snapshot.resistor_range)
        if snapshot.source_mv is not None:
            self.source_spin.blockSignals(True)
            self.source_spin.setValue(snapshot.source_mv)
            self.source_spin.blockSignals(False)
        self.vdd_spin.blockSignals(True)
        self.vdd_spin.setValue(snapshot.vdd_mv)
        self.vdd_spin.blockSignals(False)
        self.spike_checkbox.blockSignals(True)
        self.spike_checkbox.setChecked(snapshot.spike_filtering)
        self.spike_checkbox.blockSignals(False)
        self.dut_button.setText("DUT 断电" if snapshot.dut_power else "DUT 上电")
        # Closing the port does not cut the supply: say so for as long as no
        # power command is known to have reached the probe.
        self.power_notice_label.setVisible(snapshot.dut_power_may_persist)

        # enablement follows the lifecycle: config needs a live connection
        for widget in (
            self.mode_combo,
            self.source_spin,
            self.set_voltage_button,
            self.dut_button,
            self.vdd_spin,
            self.spike_checkbox,
            self.range_combo,
        ):
            widget.setEnabled(connected)
        self.start_button.setEnabled(state is ProbeState.CONNECTED)
        self.stop_button.setEnabled(state is ProbeState.STREAMING)
        self.connect_button.setEnabled(state in (ProbeState.DISCONNECTED, ProbeState.ERROR))
        self.disconnect_button.setEnabled(state is not ProbeState.DISCONNECTED)
        self.refresh_button.setEnabled(self._refresh_allowed())

        calibrated = snapshot.is_calibrated
        self.uncal_label.setVisible(calibrated is False and connected)

        self._apply_stats_values(snapshot.stats)
        self._update_capture_label(snapshot)
        if snapshot.error is not None:
            self._show_error(f"{snapshot.error.message}")
        elif state.value == "error":
            self._show_error("设备进入错误状态")

    def _device_text(self, snapshot: ProbeSnapshot) -> str:
        if snapshot.port is None:
            return "未连接设备"
        text = snapshot.port
        if snapshot.identity is not None:
            text += " · 已校准" if snapshot.identity.calibrated else " · 未校准"
        return text

    def _sync_combo(self, combo: QComboBox, value: object) -> None:
        if value is None:
            return
        index = combo.findData(value)
        if index >= 0:
            combo.blockSignals(True)
            combo.setCurrentIndex(index)
            combo.blockSignals(False)

    def _apply_stats_values(self, stats: PowerStats) -> None:
        self.samples_label.setText(f"样本 {stats.n_samples:,}")
        self.duration_label.setText(f"时长 {stats.duration_s:.2f} s")
        # No finite sample - nothing has arrived yet, or every sample was lost:
        # the accumulators are zero and "均值 0 nA" would read as a measured
        # zero current. Min/max already say "–"; mean, charge and energy do too.
        measured = stats.max_ua is not None
        self.mean_label.setText(
            "均值 –" if not measured else f"均值 {format_current_ua(stats.mean_ua)}"
        )
        self.min_label.setText(
            "最小 –" if stats.min_ua is None else f"最小 {format_current_ua(stats.min_ua)}"
        )
        self.max_label.setText(
            "最大 –" if stats.max_ua is None else f"最大 {format_current_ua(stats.max_ua)}"
        )
        self.charge_label.setText("电量 –" if not measured else f"电量 {stats.charge_uc:.3g} µC")
        self.energy_label.setText("能量 –" if not measured else f"能量 {stats.energy_uj:.3g} µJ")
        self.missed_label.setText(
            f"丢样 {stats.missed_samples:,}（{stats.missed_ratio * 100:.1f}%）"
        )
        if stats.measured_rate_hz > 0:
            self.rate_label.setText(f"实测采样率 {stats.measured_rate_hz:,.0f} Sa/s")
        else:
            self.rate_label.setText("实测采样率 –")

    def _update_capture_label(self, snapshot: ProbeSnapshot) -> None:
        if snapshot.capture_active:
            self.capture_label.setText(f"落盘中：{snapshot.capture_id or ''}")
            if snapshot.capture_path is not None:
                self.capture_label.setToolTip(str(snapshot.capture_path))
        elif snapshot.capture_path is not None:
            self.capture_label.setText(f"已保存：{snapshot.capture_path.name}")
            self.capture_label.setToolTip(str(snapshot.capture_path))
        else:
            self.capture_label.setText("落盘：开始测量后自动保存")
            self.capture_label.setToolTip("每次测量自动写入工作区 sessions 目录（npz）")

    # ---- device enumeration (background thread -> signals) ----------------------------

    def _refresh_allowed(self) -> bool:
        """Refresh is offered when idle and not already enumerating.

        Not while connecting (that list is about to be superseded) and not
        while measuring: discovery runs on the thread that reads the stream,
        so it would stall the measurement - and the service refuses it anyway.
        """
        state = self._snapshot.state if self._snapshot is not None else ProbeState.DISCONNECTED
        return (
            not self._enumerating
            and state not in (ProbeState.CONNECTING, ProbeState.STREAMING)
        )

    def _enumeration_finished(self) -> None:
        """An enumeration reported back: the *current* state decides, not the thread."""
        self._enumerating = False
        self.refresh_button.setEnabled(self._refresh_allowed())

    def _on_refresh_clicked(self) -> None:
        if not self._refresh_confirmed:
            if not self._confirmer(
                "刷新设备列表",
                "刷新会打开所有“看起来是 Nordic 设备”的串口（包括 nRF52 DK 等开发板），"
                "翻转 DTR 并写入一个 0x19 字节。这个扫描不会自动连接 PPK2。继续？",
            ):
                return
            self._refresh_confirmed = True
        self._last_selected_port = self._selected_port()  # kept across the re-population
        self._enumerating = True
        self.refresh_button.setEnabled(False)
        self.device_combo.blockSignals(True)
        self.device_combo.clear()
        self.device_combo.addItem("枚举中…", None)
        self.device_combo.blockSignals(False)

        def work() -> None:
            try:
                devices = self._api.list_devices()
            except Exception as exc:  # noqa: BLE001 - every failure must be visible
                self._devices_failed.emit(f"枚举设备失败：{exc}")
            else:
                self._devices_ready.emit(devices)

        threading.Thread(target=work, daemon=True).start()

    def _on_devices_ready(self, devices: object) -> None:
        assert isinstance(devices, list)
        self._enumeration_finished()
        previous = self._last_selected_port
        self.device_combo.blockSignals(True)
        self.device_combo.clear()
        ports = [info.device for info in devices if isinstance(info, ProbeInfo)]
        if not devices:
            self.device_combo.addItem("未找到 PPK2 设备", None)
        else:
            for info in devices:
                self.device_combo.addItem(info.display_name, info.device)
        if previous is not None and previous in ports:
            self._sync_combo(self.device_combo, previous)
        elif previous is not None:
            self.device_combo.setEditText(previous)  # a hand-typed port survives a refresh
        self.device_combo.blockSignals(False)

    def _on_devices_failed(self, message: str) -> None:
        self._enumeration_finished()
        self.device_combo.blockSignals(True)
        self.device_combo.clear()
        self.device_combo.addItem("枚举失败", None)
        self.device_combo.blockSignals(False)
        self._show_error(message)

    # ---- connection -------------------------------------------------------------------

    def _selected_port(self) -> str | None:
        """The port to open: a listed entry's own port, or exactly what was typed.

        Once the text differs from the selected entry's, the entry's data is
        stale (the user edited it into another port) and the text wins.
        """
        combo = self.device_combo
        index = combo.currentIndex()
        text = combo.currentText().strip()
        if 0 <= index < combo.count() and text == combo.itemText(index):
            data = combo.itemData(index)  # an untouched entry, or a hint item (None)
            return data if isinstance(data, str) and data else None
        return text or None

    def _on_connect_clicked(self) -> None:
        port = self._selected_port()
        if port is None:
            self._show_error("请先刷新并选择一个 PPK2 设备")
            return
        try:
            self._api.connect(port)
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"连接失败：{exc}")
        else:
            self._clear_error()

    def _on_disconnect_clicked(self) -> None:
        power_off_first = False
        if self._dut_powered():
            # Closing the port leaves the PPK2 powering the DUT: the user decides.
            power_off_first = self._confirmer(
                "断开连接确认",
                f"PPK2（端口 {self._port_for_message()}）正在向被测设备输出 "
                f"{self._voltage_for_message()} mV，断开连接不会切断这路供电。\n"
                "是否先给被测设备断电再断开？（选「No」= 保持供电，只断开连接）",
            )
        try:
            if power_off_first:
                # Queued ahead of the close and the worker keeps the order; a
                # power-off that fails to reach the probe is reported, not lost.
                self._api.set_dut_power(False)
            self._api.disconnect()
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"断开失败：{exc}")
        else:
            self._clear_error()

    # ---- configuration ------------------------------------------------------------------

    def _on_mode_changed(self, _index: int) -> None:
        mode = self.mode_combo.currentData()
        if mode is None:
            return
        try:
            self._api.set_mode(mode)
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"设置模式失败：{exc}")
            self._sync_combo(self.mode_combo, self._snapshot.mode if self._snapshot else None)
        else:
            self._clear_error()

    def _on_set_voltage_clicked(self) -> None:
        millivolts = self.source_spin.value()
        try:
            if self._dut_powered():
                port = self._port_for_message()
                confirmed = self._confirmer(
                    "修改输出电压确认",
                    f"PPK2（端口 {port}）正在向被测设备供电，"
                    f"即将把输出电压改为 {millivolts} mV。确认？",
                )
                if not confirmed:
                    return
                self._api.set_source_voltage(millivolts, confirmed=True)
            else:
                self._api.set_source_voltage(millivolts)
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"设置电压失败：{exc}")
        else:
            self._clear_error()

    def _on_dut_power_clicked(self) -> None:
        try:
            if not self._dut_powered():
                millivolts = self._voltage_for_message()
                port = self._port_for_message()
                confirmed = self._confirmer(
                    "DUT 上电确认",
                    f"即将通过 PPK2（端口 {port}）向被测设备输出 {millivolts} mV 供电。确认？",
                )
                if not confirmed:
                    return
                self._api.set_dut_power(True, confirmed=True)
            else:
                self._api.set_dut_power(False)  # 断电无需确认
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"DUT 供电操作失败：{exc}")
        else:
            self._clear_error()

    def _on_vdd_changed(self, millivolts: int) -> None:
        try:
            self._api.set_vdd(int(millivolts))
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"设置 VDD 失败：{exc}")
            previous = self._snapshot.vdd_mv if self._snapshot else None
            if previous is not None:
                self.vdd_spin.blockSignals(True)
                self.vdd_spin.setValue(previous)
                self.vdd_spin.blockSignals(False)
        else:
            self._clear_error()

    def _on_spike_toggled(self, on: bool) -> None:
        try:
            self._api.set_spike_filtering(bool(on))
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"设置尖峰滤波失败：{exc}")
            self.spike_checkbox.blockSignals(True)
            self.spike_checkbox.setChecked(not on)
            self.spike_checkbox.blockSignals(False)
        else:
            self._clear_error()

    def _on_range_changed(self, _index: int) -> None:
        value = self.range_combo.currentData()
        try:
            self._api.set_resistor_range(value)
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"设置量程失败：{exc}")
            previous = self._snapshot.resistor_range if self._snapshot else None
            self._sync_combo(self.range_combo, previous)
        else:
            self._clear_error()

    # ---- measurement -----------------------------------------------------------------

    def _on_start_clicked(self) -> None:
        try:
            self._api.start_measurement()
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"开始测量失败：{exc}")
        else:
            self._clear_error()
            self.notice_label.hide()

    def _on_stop_clicked(self) -> None:
        try:
            self._api.stop_measurement()
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"停止测量失败：{exc}")
        else:
            self._clear_error()

    # ---- display-only actions -------------------------------------------------------

    def _on_window_changed(self, _index: int) -> None:
        self.chart.set_window_seconds(self.window_combo.currentData())

    def show_overflow(self, dropped: int) -> None:
        """Visible hint that the display bridge dropped events (never data).

        Then re-read the service: whatever state or statistics event was lost
        is healed from the source of truth instead of leaving controls stale.
        """
        current = self._api.snapshot()
        self.apply_snapshot(current)
        self.apply_stats(current)
        self.notice_label.setText(
            f"⚠ 显示跟不上，已丢弃 {dropped} 条显示事件；测量与落盘不受影响"
        )
        self.notice_label.show()

    # ---- helpers ---------------------------------------------------------------------

    def _dut_powered(self) -> bool:
        return bool(self._snapshot is not None and self._snapshot.dut_power)

    def _port_for_message(self) -> str:
        if self._snapshot is not None and self._snapshot.port:
            return self._snapshot.port
        return self._selected_port() or "未知端口"

    def _voltage_for_message(self) -> int:
        if self._snapshot is not None and self._snapshot.source_mv is not None:
            return self._snapshot.source_mv
        return self.source_spin.value()

    def _show_error(self, message: str) -> None:
        palette = self.error_label.palette()
        palette.setColor(QPalette.ColorRole.WindowText, QColor("#cf222e"))
        self.error_label.setPalette(palette)
        self.error_label.setText(f"⚠ {message}")
        self.error_label.show()

    def _clear_error(self) -> None:
        self.error_label.hide()

    # ---- test/error introspection helpers --------------------------------------------

    def error_text(self) -> str:
        """The current inline error message ('' when none)."""
        return self.error_label.text()

    def error_visible(self) -> bool:
        return not self.error_label.isHidden()


def make_disconnected_snapshot() -> ProbeSnapshot:
    """The initial snapshot a pane renders before any event arrives."""
    return ProbeSnapshot(revision=0, state=ProbeState.DISCONNECTED)
