"""The production-test pane: plan editor, run controls, verdicts and transcript.

All requests go through the injected :class:`AutotestApi`; every call that can
raise is wrapped so nothing escapes a Qt slot. The pane never opens a port by
itself and never reads serial bytes: opening a port is one button (with the
DTR/RTS warning in the dialog), and the runtime forwards events here through
the bridge.
"""

from __future__ import annotations

from collections.abc import Callable
from datetime import datetime
from pathlib import Path

from PyQt6.QtCore import QUrl
from PyQt6.QtGui import QBrush, QColor, QDesktopServices, QFontDatabase
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QCheckBox,
    QComboBox,
    QDialog,
    QFileDialog,
    QHBoxLayout,
    QLabel,
    QPlainTextEdit,
    QPushButton,
    QSpinBox,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsError, SettingsService
from egt.shared.codecs import format_hex, safe_decode
from egt.tools.autotest.application.dtos import (
    RunSnapshot,
    RunState,
    SerialDirection,
    StepResult,
    TranscriptEntry,
    Verdict,
)
from egt.tools.autotest.application.facade import AutotestApi
from egt.tools.autotest.presentation.flow_editor import FlowEditorDialog
from egt.tools.autotest.presentation.open_dialog import OpenSerialDialog

SETTING_PLAN = "autotest.plan"
SETTING_REPEAT = "autotest.repeat"
SETTING_STOP_ON_FAIL = "autotest.stop_on_fail"

_MAX_TABLE_ROWS = 5000
_MAX_TRANSCRIPT_BLOCKS = 20_000
_MAX_CELL_CHARS = 120
_MAX_TRANSCRIPT_CHARS = 400

DEFAULT_PLAN = """{
  "name": "示例产测",
  "encoding": "utf-8",
  "steps": [
    {"name": "握手", "send": "AT\\r\\n", "expect": "OK", "timeout_ms": 1000},
    {"name": "读版本", "send": "AT+VER?\\r\\n", "expect": "VER=", "timeout_ms": 1000, "retries": 1},
    {"name": "等待稳定", "delay_ms": 300}
  ]
}
"""

_COLUMNS = ("轮次", "步骤", "结果", "耗时", "发送", "回复", "错误")


class AutotestPane(QWidget):
    """The tool's only pane: plan, controls and the run's record."""

    def __init__(
        self,
        api: AutotestApi,
        *,
        settings: SettingsService | None = None,
        file_picker: Callable[[], str | None] | None = None,
        save_picker: Callable[[], str | None] | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._settings = settings if settings is not None else SettingsService()
        self._file_picker = file_picker or self._default_file_picker
        self._save_picker = save_picker or self._default_save_picker
        self._last_run_started = 0
        self._attaching = False

        # ---- source row -------------------------------------------------------
        self.session_combo = QComboBox()
        self.session_combo.setMinimumWidth(220)
        self.session_combo.currentIndexChanged.connect(self._on_session_selected)
        self.refresh_button = QPushButton("刷新")
        self.refresh_button.clicked.connect(self._on_refresh_sessions)
        self.open_button = QPushButton("打开串口…")
        self.open_button.clicked.connect(self._on_open_serial)
        self.detach_button = QPushButton("断开")
        self.detach_button.clicked.connect(self._on_detach)
        self.source_status = QLabel("未选择串口会话")

        source_row = QHBoxLayout()
        source_row.addWidget(QLabel("串口会话"))
        source_row.addWidget(self.session_combo, 1)
        source_row.addWidget(self.refresh_button)
        source_row.addWidget(self.open_button)
        source_row.addWidget(self.detach_button)
        source_row.addWidget(self.source_status)

        # ---- plan -------------------------------------------------------------
        self.plan_edit = QPlainTextEdit()
        self.plan_edit.setFont(QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont))
        self.plan_edit.setPlaceholderText("JSON 产测计划：send / expect / timeout_ms / retries …")
        self.plan_edit.setMinimumHeight(150)
        self.plan_edit.setMaximumBlockCount(20_000)
        stored_plan = self._settings.get(SETTING_PLAN)
        initial_plan = stored_plan if isinstance(stored_plan, str) and stored_plan else DEFAULT_PLAN
        self.plan_edit.setPlainText(initial_plan)

        self.validate_button = QPushButton("校验")
        self.validate_button.clicked.connect(self._on_validate)
        self.load_button = QPushButton("加载…")
        self.load_button.clicked.connect(self._on_load_plan)
        self.save_button = QPushButton("保存…")
        self.save_button.clicked.connect(self._on_save_plan)
        self.visual_button = QPushButton("可视化编辑…")
        self.visual_button.clicked.connect(self._on_visual_edit)
        self.plan_status = QLabel("")

        plan_row = QHBoxLayout()
        plan_row.addWidget(QLabel("产测计划（JSON）"))
        plan_row.addWidget(self.plan_status, 1)
        plan_row.addWidget(self.validate_button)
        plan_row.addWidget(self.visual_button)
        plan_row.addWidget(self.load_button)
        plan_row.addWidget(self.save_button)

        # ---- run controls -----------------------------------------------------
        self.start_button = QPushButton("开始")
        self.start_button.clicked.connect(self._on_start)
        self.stop_button = QPushButton("停止")
        self.stop_button.clicked.connect(self._on_stop)
        self.stop_button.setEnabled(False)
        self.repeat_spin = QSpinBox()
        self.repeat_spin.setRange(1, 10_000)
        self.repeat_spin.setValue(self._stored_repeat())
        self.repeat_spin.setToolTip("整套计划重复执行的次数（例如逐台产测）")
        self.stop_on_fail_check = QCheckBox("失败即停")
        self.stop_on_fail_check.setChecked(self._stored_stop_on_fail())
        self.run_status = QLabel("空闲")
        self.summary_label = QLabel("")

        run_row = QHBoxLayout()
        run_row.addWidget(self.start_button)
        run_row.addWidget(self.stop_button)
        run_row.addWidget(QLabel("重复"))
        run_row.addWidget(self.repeat_spin)
        run_row.addWidget(QLabel("次"))
        run_row.addWidget(self.stop_on_fail_check)
        run_row.addWidget(self.run_status, 1)
        run_row.addWidget(self.summary_label)

        # ---- results / transcript --------------------------------------------
        self.result_table = QTableWidget(0, len(_COLUMNS))
        self.result_table.setHorizontalHeaderLabels(list(_COLUMNS))
        self.result_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.result_table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.result_table.verticalHeader().setVisible(False)
        self.result_table.horizontalHeader().setStretchLastSection(True)

        self.transcript_view = QPlainTextEdit()
        self.transcript_view.setReadOnly(True)
        self.transcript_view.setLineWrapMode(QPlainTextEdit.LineWrapMode.NoWrap)
        self.transcript_view.setMaximumBlockCount(_MAX_TRANSCRIPT_BLOCKS)
        self.transcript_view.setFont(
            QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont)
        )

        self.tabs = QTabWidget()
        self.tabs.setDocumentMode(True)
        self.tabs.addTab(self.result_table, "结果")
        self.tabs.addTab(self.transcript_view, "收发记录")

        # ---- report + errors --------------------------------------------------
        self.report_label = QLabel("报告：尚未生成")
        self.report_label.setWordWrap(True)
        self.open_report_button = QPushButton("打开报告目录")
        self.open_report_button.setEnabled(False)
        self.open_report_button.clicked.connect(self._on_open_report)
        self.error_label = QLabel("")
        self.error_label.setWordWrap(True)
        self.error_label.setStyleSheet("QLabel { color: #cf222e; }")

        report_row = QHBoxLayout()
        report_row.addWidget(self.report_label, 1)
        report_row.addWidget(self.open_report_button)

        layout = QVBoxLayout(self)
        layout.addLayout(source_row)
        layout.addLayout(plan_row)
        layout.addWidget(self.plan_edit)
        layout.addLayout(run_row)
        layout.addWidget(self.tabs, 1)
        layout.addLayout(report_row)
        layout.addWidget(self.error_label)

        self._refresh_sessions()
        self._apply_enabled(RunState.IDLE)

    # ---- settings (read only here) ------------------------------------------------

    def _stored_repeat(self) -> int:
        value = self._settings.get(SETTING_REPEAT)
        if isinstance(value, int) and not isinstance(value, bool) and 1 <= value <= 10_000:
            return value
        return 1

    def _stored_stop_on_fail(self) -> bool:
        value = self._settings.get(SETTING_STOP_ON_FAIL)
        return value if isinstance(value, bool) else True

    def _persist(self) -> None:
        try:
            self._settings.set(SETTING_PLAN, self.plan_edit.toPlainText(), save=False)
            self._settings.set(SETTING_REPEAT, self.repeat_spin.value(), save=False)
            self._settings.set(
                SETTING_STOP_ON_FAIL, self.stop_on_fail_check.isChecked(), save=False
            )
            self._settings.save()
        except SettingsError as exc:
            self._show_error(f"无法保存产测设置：{exc}")

    # ---- file pickers ------------------------------------------------------------

    def _default_file_picker(self) -> str | None:
        path, _ = QFileDialog.getOpenFileName(
            self, "加载产测计划", "", "JSON 计划 (*.json);;所有文件 (*)"
        )
        return path or None

    def _default_save_picker(self) -> str | None:
        path, _ = QFileDialog.getSaveFileName(
            self, "保存产测计划", "autotest_plan.json", "JSON 计划 (*.json);;所有文件 (*)"
        )
        return path or None

    # ---- slots: source -----------------------------------------------------------

    def _on_refresh_sessions(self) -> None:
        self._refresh_sessions()

    def _refresh_sessions(self) -> None:
        current = self.session_combo.currentData()
        try:
            sessions = self._api.list_sessions()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"刷新串口会话失败：{exc}")
            return
        self.session_combo.blockSignals(True)
        try:
            self.session_combo.clear()
            for choice in sessions:
                suffix = "" if choice.is_open else "（打开中）"
                self.session_combo.addItem(f"{choice.label}{suffix}", choice.session_id)
            index = self.session_combo.findData(current)
            if index >= 0:
                self.session_combo.setCurrentIndex(index)
        finally:
            self.session_combo.blockSignals(False)
        self.detach_button.setEnabled(bool(sessions))
        if not sessions:
            self.source_status.setText("没有可用的串口会话")

    def _on_session_selected(self, _index: int) -> None:
        session_id = self.session_combo.currentData()
        if not isinstance(session_id, str) or self._attaching:
            return
        self._attaching = True
        try:
            self._api.attach(session_id)
            self.source_status.setText(f"已连接：{self.session_combo.currentText()}")
            self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"连接串口会话失败：{exc}")
            self.source_status.setText("未连接")
        finally:
            self._attaching = False

    def _on_open_serial(self) -> None:
        try:
            dialog = OpenSerialDialog(self._api, self._settings, self)
            if dialog.exec() != QDialog.DialogCode.Accepted:
                return
            endpoint = dialog.endpoint
            if not endpoint:
                return
            self._api.open_serial(endpoint, baudrate=dialog.baudrate, label=dialog.label)
            self._refresh_sessions()
            index = self.session_combo.findData(self._api.snapshot().source_id)
            if index >= 0:
                self.session_combo.blockSignals(True)
                self.session_combo.setCurrentIndex(index)
                self.session_combo.blockSignals(False)
            self.source_status.setText(f"已打开：{endpoint}")
            self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"打开串口失败：{exc}")

    def _on_detach(self) -> None:
        try:
            self._api.detach()
            self.source_status.setText("未选择串口会话")
            self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"断开串口会话失败：{exc}")

    # ---- slots: plan -------------------------------------------------------------

    def _on_validate(self) -> None:
        try:
            plan = self._api.load_plan(self.plan_edit.toPlainText())
            self.plan_status.setText(f"✓ {plan.name}：{len(plan.steps)} 个步骤")
            self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self.plan_status.setText("计划无效")
            self._show_error(f"计划无效：{exc}")

    def _on_visual_edit(self) -> None:
        try:
            dialog = FlowEditorDialog(self.plan_edit.toPlainText(), self)
            if dialog.exec() == QDialog.DialogCode.Accepted:
                self.plan_edit.setPlainText(dialog.plan_text)
                self.plan_status.setText("已从可视化编辑器更新")
                self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"可视化编辑失败：{exc}")

    def _on_load_plan(self) -> None:
        try:
            path = self._file_picker()
            if not path:
                return
            self.plan_edit.setPlainText(Path(path).read_text(encoding="utf-8"))
            self.plan_status.setText(f"已加载 {Path(path).name}")
            self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"加载计划失败：{exc}")

    def _on_save_plan(self) -> None:
        try:
            path = self._save_picker()
            if not path:
                return
            Path(path).write_text(self.plan_edit.toPlainText(), encoding="utf-8")
            self.plan_status.setText(f"已保存 {Path(path).name}")
            self._show_error("")
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"保存计划失败：{exc}")

    # ---- slots: run --------------------------------------------------------------

    def _on_start(self) -> None:
        try:
            self._api.start(
                self.plan_edit.toPlainText(),
                repeat=self.repeat_spin.value(),
                stop_on_fail=self.stop_on_fail_check.isChecked(),
            )
            self._show_error("")
            self._persist()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"无法开始产测：{exc}")

    def _on_stop(self) -> None:
        try:
            self._api.stop()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"停止产测失败：{exc}")

    def _on_open_report(self) -> None:
        path = self.report_label.property("report_dir")
        if isinstance(path, str) and path:
            QDesktopServices.openUrl(QUrl.fromLocalFile(path))

    # ---- events from the module (GUI thread) ------------------------------------

    def apply_snapshot(self, snapshot: RunSnapshot) -> None:
        """Apply state, progress, counts and the report path (idempotent)."""
        if snapshot.state is RunState.RUNNING and snapshot.started_ns != self._last_run_started:
            self._last_run_started = snapshot.started_ns
            self._clear_run_view()
        if snapshot.source_id is not None:
            index = self.session_combo.findData(snapshot.source_id)
            if index >= 0 and index != self.session_combo.currentIndex():
                self.session_combo.blockSignals(True)
                self.session_combo.setCurrentIndex(index)
                self.session_combo.blockSignals(False)
            self.source_status.setText(f"已连接：{snapshot.source_label or snapshot.source_id}")
        self._apply_enabled(snapshot.state)
        if snapshot.total_steps:
            progress = (
                f"轮次 {snapshot.iteration}/{snapshot.total_iterations} · "
                f"步骤 {min(snapshot.step_index + 1, snapshot.total_steps)}/{snapshot.total_steps}"
            )
            if snapshot.current_step:
                progress += f" · {snapshot.current_step}"
            self.run_status.setText(progress)
        else:
            self.run_status.setText(_STATE_TEXT.get(snapshot.state, snapshot.state.value))
        self.summary_label.setText(
            f"通过 {snapshot.passed} · 失败 {snapshot.failed} · 跳过 {snapshot.skipped}"
        )
        if snapshot.report_dir:
            self.report_label.setText(f"报告：{snapshot.report_dir}")
            self.report_label.setProperty("report_dir", snapshot.report_dir)
            self.open_report_button.setEnabled(True)
        if snapshot.dropped_results or snapshot.dropped_events:
            self._show_error(
                f"界面丢弃了 {snapshot.dropped_results} 条结果、"
                f"{snapshot.dropped_events} 条串口事件（报告文件仍完整）"
            )
        elif snapshot.error:
            self._show_error(snapshot.error)
        else:
            self._show_error("")

    def apply_result(self, result: StepResult) -> None:
        """Append one verdict; the table is bounded (older rows scroll away)."""
        if self.result_table.rowCount() >= _MAX_TABLE_ROWS:
            self.result_table.removeRow(0)
        row = self.result_table.rowCount()
        self.result_table.insertRow(row)
        values = (
            str(result.iteration),
            f"{result.path or result.index + 1}. {result.name}",
            result.verdict.value,
            f"{result.elapsed_ms} ms",
            _preview(result.sent),
            _preview(result.received),
            result.error or "",
        )
        for column, text in enumerate(values):
            item = QTableWidgetItem(text)
            if column == 2:
                color = {
                    Verdict.PASS: "#1a7f37",
                    Verdict.FAIL: "#cf222e",
                    Verdict.SKIP: "#6e7781",
                }[result.verdict]
                item.setForeground(QBrush(QColor(color)))
            item.setToolTip(text)
            self.result_table.setItem(row, column, item)
        self.result_table.scrollToBottom()

    def apply_transcript(self, entry: TranscriptEntry) -> None:
        """Append one TX/RX/notice line, bounded by the view's block limit."""
        stamp = datetime.fromtimestamp(entry.wall_ns / 1_000_000_000).strftime("%H:%M:%S.%f")[
            :-3
        ]
        if entry.direction is SerialDirection.SYS:
            text = safe_decode(entry.data, "utf-8")
        else:
            text = f"{format_hex(entry.data[:64])} | {safe_decode(entry.data, 'utf-8')!r}"
        line = f"[{stamp}] {entry.direction.value} {text}"
        if len(line) > _MAX_TRANSCRIPT_CHARS:
            line = line[:_MAX_TRANSCRIPT_CHARS] + "…"
        self.transcript_view.appendPlainText(line)

    def show_overflow(self, dropped: int) -> None:
        if dropped > 0:
            self._show_error(f"界面队列溢出，丢失 {dropped} 条显示事件（报告文件仍完整）")

    def clear_run_view(self) -> None:
        self._clear_run_view()

    def _clear_run_view(self) -> None:
        self.result_table.setRowCount(0)
        self.transcript_view.clear()

    # ---- internals ---------------------------------------------------------------

    def _apply_enabled(self, state: RunState) -> None:
        active = state.is_active
        self.start_button.setEnabled(not active)
        self.stop_button.setEnabled(active)
        self.plan_edit.setReadOnly(active)
        self.load_button.setEnabled(not active)
        self.save_button.setEnabled(not active)
        self.validate_button.setEnabled(not active)
        self.visual_button.setEnabled(not active)
        self.session_combo.setEnabled(not active)
        self.open_button.setEnabled(not active)
        self.detach_button.setEnabled(not active and self.session_combo.count() > 0)
        self.repeat_spin.setEnabled(not active)
        self.stop_on_fail_check.setEnabled(not active)
        if active:
            self.run_status.setText(
                "正在停止…" if state is RunState.STOPPING else "正在运行…"
            )

    def _show_error(self, message: str) -> None:
        self.error_label.setText(message)


_STATE_TEXT = {
    RunState.IDLE: "空闲",
    RunState.RUNNING: "正在运行…",
    RunState.STOPPING: "正在停止…",
    RunState.FINISHED: "已完成",
    RunState.STOPPED: "已停止",
    RunState.ERROR: "出错",
}


def _preview(data: bytes) -> str:
    if not data:
        return ""
    shown = data[:32]
    text = format_hex(shown)
    if len(data) > len(shown):
        text += " …"
    return text[:_MAX_CELL_CHARS]
