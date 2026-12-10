"""End-to-end GUI tests on the real object graph: mock backends, offscreen.

This is the proof of the whole chain on the display side::

    sim transport -> session worker (pipeline) -> SessionBridge -> ReceiveView

and of the decoupling claims: pausing the display must not stop ingestion or
capture, switching the display format must not touch the transport.
"""

from __future__ import annotations

import logging
import os
import subprocess
import sys
import threading
from pathlib import Path
from types import SimpleNamespace

import pytest
from PyQt6.QtWidgets import QApplication
from pytestqt.exceptions import TimeoutError as QtTimeoutError

from egt.app import cli, demo
from egt.app.bootstrap import AppServices, build_services
from egt.app.demo import (
    DEMO_GREETING,
    open_demo_sessions,
    start_heatmap_demo,
    start_plot_demo,
    start_power_demo,
)
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.presentation.view import HeatmapPane
from egt.tools.plot.presentation.view import PlotPane
from egt.tools.ppk2.presentation.view import Ppk2ToolPane
from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.infrastructure.binlog import read_binlog
from egt.tools.serial.presentation.formatters import DisplayMode
from egt.tools.serial.presentation.session_view import SessionView
from egt.tools.socket.presentation.view import SocketPane

pytestmark = pytest.mark.gui

SETTLE_MS = 4000


def receive_text(window, session_id: str) -> str:
    for view in window.findChildren(SessionView):
        if view.session_id == session_id:
            return view.receive_view.toPlainText()
    raise AssertionError(f"no SessionView for {session_id}")


def line_count(path: Path) -> int:
    return path.read_text(encoding="utf-8").count("\n")


def view_of(window, session_id: str) -> SessionView:
    for view in window.findChildren(SessionView):
        if view.session_id == session_id:
            return view
    raise AssertionError(f"no SessionView for {session_id}")


@pytest.fixture()
def workbench(qtbot, tmp_path: Path):
    """The real app in mock mode with the three demo sessions opened at once."""
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    ids = open_demo_sessions(window, services, settle_ms=0)
    yield services, window, ids, tmp_path
    window.shutdown_tools()
    services.shutdown()


def test_demo_opens_three_sessions_in_separate_editor_columns(workbench) -> None:
    _services, window, ids, _tmp = workbench
    assert len(ids) == 3
    assert window.active_tools() == ("serial",)
    # workbench sidebar tab + one editor column per session
    assert window.pane_count() == 4
    assert window._panes["serial.workbench"].tabs is window._sidebar
    columns = []
    for sid in ids:
        record = window._panes[f"serial.session.{sid}"]
        assert record.tabs.count() == 1  # nothing hides behind a tab
        assert record.tabs.indexOf(record.widget) >= 0
        assert record.tabs.isVisible()
        columns.append(record.tabs)
    assert len({id(column) for column in columns}) == 3
    assert len(window.findChildren(SessionView)) == 3


def test_records_flow_from_transport_to_screen(workbench, qtbot) -> None:
    _services, window, (sensor, binary, echo), _tmp = workbench
    qtbot.waitUntil(lambda: "T=" in receive_text(window, sensor), timeout=SETTLE_MS)
    # binary frames are shown as hex, so the sync bytes appear as text
    qtbot.waitUntil(lambda: "AA 55" in receive_text(window, binary), timeout=SETTLE_MS)
    # the echo device greets on open, and the demo typed a line into it
    qtbot.waitUntil(lambda: "ready" in receive_text(window, echo), timeout=SETTLE_MS)


def test_typed_line_is_sent_and_echoed_back_onto_the_screen(workbench, qtbot) -> None:
    services, window, (_sensor, _binary, echo), _tmp = workbench
    qtbot.waitUntil(
        lambda: services.serial_api.session(echo).state is SessionState.OPEN, timeout=SETTLE_MS
    )
    # Short enough to sit inside one 16-byte row, so the MIXED view's ASCII column
    # shows it whole (a longer line is legitimately split across rows).
    line = "ping42\r\n"
    view = view_of(window, echo)
    view.send_panel.send_requested.emit(line.encode("utf-8"))  # what the Send button emits

    def both_directions_on_screen() -> bool:
        text = receive_text(window, echo)
        return text.count("ping42") >= 2  # our TX line and the device's echo

    qtbot.waitUntil(both_directions_on_screen, timeout=SETTLE_MS)
    qtbot.waitUntil(
        lambda: services.serial_api.session(echo).stats.tx_bytes >= len(line.encode()),
        timeout=SETTLE_MS,
    )


def test_switching_display_format_rerenders_what_is_already_there(workbench, qtbot) -> None:
    """Display-only change: existing records are re-rendered; no new data is needed."""
    _services, window, (sensor, _binary, _echo), _tmp = workbench
    qtbot.waitUntil(lambda: "T=" in receive_text(window, sensor), timeout=SETTLE_MS)
    view = view_of(window, sensor)

    view.display_combo.setCurrentIndex(view.display_combo.findData(DisplayMode.HEX))

    text = receive_text(window, sensor)
    assert "54 3D" in text  # "T=" in hex: the same records, formatted differently
    assert "T=" not in text


def test_paused_display_freezes_while_capture_keeps_recording(workbench, qtbot) -> None:
    """The decoupling evidence: display paused, ingest and capture unaffected."""
    services, window, (sensor, _binary, _echo), _tmp = workbench
    qtbot.waitUntil(lambda: "T=" in receive_text(window, sensor), timeout=SETTLE_MS)
    view = view_of(window, sensor)
    capture = services.serial_api.session(sensor).capture
    assert capture is not None

    view.pause_checkbox.setChecked(True)
    frozen_screen = receive_text(window, sensor)
    frozen_lines = line_count(capture.text_path)

    # the simulated sensor emits a line every 200 ms: wait until three more landed on disk
    qtbot.waitUntil(lambda: line_count(capture.text_path) >= frozen_lines + 3, timeout=SETTLE_MS)
    assert receive_text(window, sensor) == frozen_screen  # nothing was rendered meanwhile
    assert view.receive_view.buffer.total_appended > 0

    view.pause_checkbox.setChecked(False)
    resumed = receive_text(window, sensor)
    assert resumed.startswith(frozen_screen)  # older lines kept, newer lines caught up
    assert len(resumed) > len(frozen_screen)


def test_closing_a_session_pane_closes_the_session(workbench, qtbot) -> None:
    services, window, (sensor, _binary, _echo), _tmp = workbench
    window.uninstall_pane(f"serial.session.{sensor}")  # what the pane's X button does
    qtbot.waitUntil(lambda: services.serial_api.session(sensor) is None, timeout=SETTLE_MS)
    assert window.pane_count() == 3
    assert len(services.serial_api.sessions()) == 2


def test_shutdown_closes_every_session_and_leaves_complete_captures(workbench, qtbot) -> None:
    services, window, ids, _tmp = workbench
    qtbot.waitUntil(lambda: "T=" in receive_text(window, ids[0]), timeout=SETTLE_MS)
    # Let every session receive something first: a capture opened on a session that
    # never got data is legitimately empty (header only, zero entries).
    qtbot.waitUntil(
        lambda: all(
            (snap := services.serial_api.session(sid)) is not None
            and snap.capture is not None
            and snap.capture.bytes_written > 0
            for sid in ids
        ),
        timeout=SETTLE_MS,
    )
    captures = [services.serial_api.session(sid).capture for sid in ids]
    assert all(capture is not None for capture in captures)

    # The counter as of the last snapshot that still carried the capture (CLOSING):
    # the sink is closed right after that, before CLOSED is published.
    final_written: dict[str, int] = {}

    class _Totals:
        def on_records(self, session_id: str, records) -> None:
            pass

        def on_session_changed(self, snapshot) -> None:
            if snapshot.capture is not None:
                final_written[snapshot.session_id] = snapshot.capture.bytes_written

        def on_stats(self, snapshot) -> None:
            pass

    unsubscribe = services.serial_api.subscribe(_Totals())
    window.shutdown_tools()
    qtbot.waitUntil(lambda: services.serial_api.sessions() == [], timeout=SETTLE_MS)
    unsubscribe()

    # CLOSED is published only after the sink is closed, so each file is final now
    # and holds exactly the bytes the counter promised - not one less.
    for sid, capture in zip(ids, captures, strict=True):
        with read_binlog(capture.raw_path) as reader:
            entries = list(reader)
            assert not reader.truncated
        assert entries
        assert sum(len(entry.data) for entry in entries) == final_written[sid]


def test_the_real_entry_point_runs_the_demo_and_exits_cleanly(tmp_path: Path) -> None:
    """``python -m egt --demo`` in a process of its own: a real exit code, real files.

    Spawned rather than called in-process on purpose - see tests/gui/conftest.py.
    """
    env = {
        **os.environ,
        "EGT_EXIT_AFTER_MS": "1800",
        "EGT_CONFIG_DIR": str(tmp_path / "config"),  # never the user's real settings
        "EGT_LOG_DIR": str(tmp_path / "logs"),
        "QT_QPA_PLATFORM": "offscreen",
    }
    for name in ("EGT_OPEN", "EGT_WORKSPACE", "EGT_DEMO"):
        env.pop(name, None)
    completed = subprocess.run(
        [sys.executable, "-m", "egt", "--demo", "--workspace", str(tmp_path)],
        env=env,
        capture_output=True,
        text=True,
        timeout=90,
        check=False,
    )
    assert completed.returncode == 0, completed.stderr[-2000:]
    assert "启动失败" not in completed.stderr
    assert (tmp_path / "config").is_dir()
    log_file = tmp_path / "logs" / "egt.log"
    assert log_file.is_file() and log_file.stat().st_size > 0  # a GUI launch would still log

    captures = list((tmp_path / "sessions").glob("serial_*/*.log"))
    assert len(captures) == 4  # three serial devices and the heatmap's matrix device
    assert any("T=" in path.read_text(encoding="utf-8") for path in captures)
    # The demo's power trace was finalised by the shutdown path, not cut off.
    traces = list((tmp_path / "sessions").glob("ppk2_*/*.npz"))
    assert len(traces) == 1 and traces[0].stat().st_size > 1_000


def test_power_demo_shows_a_live_trace_on_the_simulated_probe(qtbot, tmp_path: Path) -> None:
    """PPK2 pane -> bridge -> chart on the real object graph, and a file at the end."""
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    started: list[bool] = []
    try:
        start_power_demo(window, services, on_done=started.append)
        try:
            qtbot.waitUntil(lambda: started == [True], timeout=SETTLE_MS)
        except QtTimeoutError:  # pytest-qt's own class, not the builtin one
            raise AssertionError(
                f"power demo did not start: started={started}, "
                f"probe={services.ppk2_api.snapshot()}, threads={threading.enumerate()}"
            ) from None

        pane = window.findChild(Ppk2ToolPane)
        assert pane is not None
        assert window.active_tools() == ("ppk2",)
        qtbot.waitUntil(lambda: pane.chart.has_data, timeout=SETTLE_MS)
        assert pane.status_badge.text() == "● 测量中"
        qtbot.waitUntil(
            lambda: services.ppk2_api.snapshot().stats.n_samples >= 2000, timeout=SETTLE_MS
        )
    finally:
        window.shutdown_tools()  # deactivation stops the measurement and finalises
        services.shutdown()

    traces = list((tmp_path / "sessions").glob("ppk2_*/*.npz"))
    assert len(traces) == 1


def test_plot_demo_draws_the_sensor_session_as_three_curves(qtbot, tmp_path: Path) -> None:
    """Sensor session -> serial facade -> plot worker -> bridge -> chart, on the real graph."""
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    try:
        ids = open_demo_sessions(window, services, settle_ms=0)
        assert start_plot_demo(window, services) is True
        pane = window.findChild(PlotPane)
        assert pane is not None and "plot" in window.active_tools()
        qtbot.waitUntil(lambda: pane.row_count >= 3, timeout=SETTLE_MS)
        assert pane.series_names == ("T", "H", "N")
        assert pane.chart.has_data and pane.error_text == ""
        # The plot reads a session that already exists: the demo opened no fourth one.
        assert len(services.serial_api.sessions()) == len(ids) == 3
    finally:
        window.shutdown_tools()  # deactivation detaches the source
        services.shutdown()
    # The detach was still queued when the worker stopped: the rows stay readable.
    assert services.plot_api.read_rows(0, 3) is not None


def test_heatmap_demo_shows_the_simulated_matrix_as_frames(qtbot, tmp_path: Path) -> None:
    """Matrix device -> serial facade -> heatmap worker -> bridge -> pane, on the real graph."""
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    try:
        assert start_heatmap_demo(window, services) is True
        assert "heatmap" in window.active_tools()
        pane = window.findChild(HeatmapPane)
        assert pane is not None and pane.error_text == ""
        qtbot.waitUntil(
            lambda: pane.shown_index is not None and pane.shown_index >= 1, timeout=SETTLE_MS
        )
        assert pane.shown_frame is not None
        assert (pane.shown_frame.rows, pane.shown_frame.cols) == (24, 32)
        # The demo's frame format is this run's only: the settings were never written.
        assert services.heatmap_api.snapshot().spec == demo.DEMO_MATRIX_SPEC
        assert "帧" in pane.frame_label.text() and "还没有帧" not in pane.frame_label.text()
        # The heatmap opened the session itself: it is the tool's own, recorded on disk.
        source = services.heatmap_api.snapshot().source
        assert source is not None and source.is_open
        assert services.heatmap_api.snapshot().owned is True
    finally:
        window.shutdown_tools()  # deactivation detaches and closes the tool's session
        services.shutdown()
    assert services.heatmap_api.snapshot().total > 0  # the frames stay readable


def test_socket_tool_shows_every_connection_in_its_own_visible_column(
    qtbot, tmp_path: Path
) -> None:
    """新建连接 -> one more independent service/pane, side by side on screen."""
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    try:
        window.activate_tool("socket")
        first = window._panes["socket.main"].widget
        first.new_button.click()
        first.new_button.click()
        assert window.active_tools() == ("socket",)
        assert window.pane_count() == 3
        ids = ("socket.main", "socket.session.2", "socket.session.3")
        columns = [window._panes[pane_id].tabs for pane_id in ids]
        assert len({id(column) for column in columns}) == 3
        assert all(column.count() == 1 and column.isVisible() for column in columns)
        assert len(window.findChildren(SocketPane)) == 3  # each pane has its own controls
    finally:
        window.shutdown_tools()  # closes all three connections and their workers
        services.shutdown()


def test_heatmap_demo_opens_no_port_when_the_tool_fails_to_show(
    qtbot, tmp_path: Path, monkeypatch
) -> None:
    """A demo step opens nothing for a pane that is not there.

    The shell reports the failed activation itself; a session opened anyway
    would sit on disk with nobody able to see or close it.
    """
    from egt.tools.heatmap.presentation.module import HeatmapToolModule

    def refuse(self, host) -> None:  # noqa: ANN001 - the module's own signature
        raise RuntimeError("dock refused")

    monkeypatch.setattr(HeatmapToolModule, "activate", refuse)
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    try:
        assert start_heatmap_demo(window, services) is False
        assert "heatmap" not in window.active_tools()
        assert services.serial_api.sessions() == []  # no device was opened
        assert services.heatmap_api.snapshot().source is None
    finally:
        window.shutdown_tools()
        services.shutdown()


def test_a_heatmap_demo_that_cannot_open_the_device_is_reported(
    qtbot, tmp_path: Path, monkeypatch
) -> None:
    # The log is not enough: a step the user will see missing must say so in
    # the workbench (the status bar / log panel).
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    reported: list[tuple[str, str]] = []
    monkeypatch.setattr(
        window, "report_error", lambda message, detail="": reported.append((message, detail))
    )

    def refuse(*_args, **_kwargs):  # noqa: ANN002, ANN003
        raise SourceError("串口打不开")

    monkeypatch.setattr(services.heatmap_api, "open_serial", refuse)
    try:
        assert start_heatmap_demo(window, services) is False
        assert reported == [("热图演示：打开模拟矩阵设备失败（详见日志）", "串口打不开")]
    finally:
        window.shutdown_tools()
        services.shutdown()


def test_the_whole_demo_fits_a_laptop_screen(qtbot, tmp_path: Path) -> None:
    """The heatmap must not add a second strip to the top of the window.

    As a strip of its own the demo asked for 1074 px of window height at
    minimum (offscreen: this test's own metric); as a tab of the plot's
    strip it asks for 852, and 917 with the real window's fonts (ADR-0012
    has the numbers). ``test_heatmap_demo_shows_the_simulated_matrix_as_frames``
    shows the tab itself works; this one pins the arrangement that keeps the
    window short.
    """
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    try:
        open_demo_sessions(window, services, settle_ms=0)
        assert start_plot_demo(window, services) is True
        assert start_heatmap_demo(window, services) is True
        # The docks settle their minimum sizes as the layout runs; the assertion
        # is the condition itself (a second strip would never come under 900).
        qtbot.waitUntil(lambda: window.minimumSizeHint().height() <= 900, timeout=3000)
        plot = window._panes["plot.main"]
        heat = window._panes["heatmap.main"]
        # One editor group with two tabs: both tools stay one click apart.
        assert plot.tabs is window._primary_tabs and heat.tabs is window._primary_tabs
        assert plot.tabs.indexOf(plot.widget) >= 0
        assert plot.tabs.indexOf(heat.widget) >= 0
        assert plot.tabs.count() == 2
    finally:
        window.shutdown_tools()
        services.shutdown()


def test_a_demo_step_that_raises_is_reported_and_the_others_still_run(monkeypatch, caplog) -> None:
    """The demo is a convenience: one step failing must not stop the rest, nor the app."""
    ran: list[str] = []

    def power(window, services) -> None:
        ran.append("power")
        raise RuntimeError("no probe answered")

    def sessions(window, services) -> tuple[str, ...]:
        ran.append("sessions")
        return ()

    def curves(window, services) -> bool:
        ran.append("curves")
        return True

    monkeypatch.setattr(
        demo, "DEMO_STEPS", (("功耗测量", power), ("串口会话", sessions), ("曲线", curves))
    )
    reported: list[str] = []
    window = SimpleNamespace(report_error=lambda message, detail="": reported.append(message))
    with caplog.at_level(logging.ERROR):
        demo.start_demo(window, SimpleNamespace())  # nothing escapes into the caller
    assert ran == ["power", "sessions", "curves"]
    assert reported == ["演示未完整启动：功耗测量（详见日志）"]
    assert "演示：功耗测量未能启动" in caplog.text


def _entry_env(config_dir: Path) -> dict[str, str]:
    env = {
        **os.environ,
        "EGT_CONFIG_DIR": str(config_dir),  # never the user's real settings
        "EGT_LOG_DIR": str(config_dir.parent / "logs"),
        "QT_QPA_PLATFORM": "offscreen",
    }
    for name in ("EGT_OPEN", "EGT_WORKSPACE", "EGT_DEMO"):
        env.pop(name, None)
    return env


_ROOT = hasattr(os, "geteuid") and os.geteuid() == 0  # root writes into read-only directories


@pytest.mark.skipif(
    sys.platform == "win32" or _ROOT,
    reason="needs a directory that chmod makes unwritable (not on Windows, not for root)",
)
def test_the_real_entry_point_runs_the_demo_with_a_settings_directory_that_cannot_be_written(
    tmp_path: Path,
) -> None:
    """Building the plot pane and saving a setting both run inside Qt slots.

    There an exception ends the process. The pane used to save the default
    window size while it was being built, so a settings directory that cannot
    be written kept it - and with it the demo - from starting at all (exit
    code 2). Now the pane writes nothing until the user changes something: the
    demo must run as if the settings were writable.
    """
    config = tmp_path / "config"
    config.mkdir()
    config.chmod(0o500)
    try:
        completed = subprocess.run(
            [sys.executable, "-m", "egt", "--demo", "--workspace", str(tmp_path)],
            env={**_entry_env(config), "EGT_EXIT_AFTER_MS": "1800"},
            capture_output=True,
            text=True,
            timeout=90,
            check=False,
        )
    finally:
        config.chmod(0o700)  # let the fixture clean up
    assert completed.returncode == 0, completed.stderr[-2000:]
    assert "启动失败" not in completed.stderr and "Traceback" not in completed.stderr
    assert not (config / "settings.json").exists()  # nothing pretends it was saved
    assert len(list((tmp_path / "sessions").glob("serial_*/*.log"))) == 4  # the demo ran
    traces = list((tmp_path / "sessions").glob("ppk2_*/*.npz"))
    assert len(traces) == 1  # its power trace was finalised by the shutdown path


@pytest.mark.app_exec  # runs app.exec() in-process: must be last (see conftest.py)
def test_runner_hands_the_window_over_for_a_screenshot(
    qtbot, tmp_path: Path, monkeypatch
) -> None:
    """``run(on_ready=...)`` is the seam the screenshot script uses."""
    from PyQt6.QtCore import QTimer

    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    shots: list[Path] = []
    # One connection on aboutToQuit: the order of the services and the guarding
    # of each live in AppServices.shutdown(), not in the entry point.
    shutdowns: list[str] = []
    original = AppServices.shutdown

    def counted(self: AppServices) -> None:
        shutdowns.append("shutdown")
        original(self)

    monkeypatch.setattr(AppServices, "shutdown", counted)

    def grab(window) -> None:
        target = tmp_path / "workbench.png"
        QTimer.singleShot(1200, lambda: shots.append(_save_grab(window, target)))

    assert cli.run(services, demo=True, exit_after_ms=2000, on_ready=grab) == 0
    assert len(shots) == 1 and shots[0].stat().st_size > 10_000
    assert shutdowns == ["shutdown"]
    assert services.serial_api.sessions() == []  # aboutToQuit shut the service down


def _save_grab(window, path: Path) -> Path:
    pixmap = window.grab()
    assert not pixmap.isNull()
    assert pixmap.save(str(path))
    return path


def test_states_reached_open_for_every_demo_session(workbench, qtbot) -> None:
    services, _window, ids, _tmp = workbench

    def all_open() -> bool:
        snapshots = [services.serial_api.session(sid) for sid in ids]
        return all(snap is not None and snap.state is SessionState.OPEN for snap in snapshots)

    qtbot.waitUntil(all_open, timeout=SETTLE_MS)
    assert "你好" in DEMO_GREETING


def test_quit_is_routed_through_the_window_close(qtbot, tmp_path: Path) -> None:
    """The OS's quit must not skip the tools' last word.

    The PPK2 tool asks whether to cut the DUT's power when it is closed; that
    question can only be asked while the event loop still runs, so ``QEvent.Quit``
    closes the window instead of ending the loop behind the tools' back.
    """
    from PyQt6.QtCore import QEvent

    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    window = services.create_main_window()
    qtbot.addWidget(window)
    window.show()
    window.activate_tool("crc")
    assert window.active_tools() == ("crc",)
    app = QApplication.instance()
    guard = cli.QuitThroughWindow(window)
    app.installEventFilter(guard)

    # Window open: the quit request is consumed and turned into a close.
    assert guard.eventFilter(app, QEvent(QEvent.Type.Quit)) is True
    qtbot.waitUntil(lambda: not window.isVisible(), timeout=SETTLE_MS)  # the window closed

    assert window.active_tools() == ()  # its closeEvent shut the tools down first
    # Closing the last window makes the app ask to quit again. That second request
    # must pass through: swallowing it too kept `egt --demo` alive forever.
    assert guard.eventFilter(app, QEvent(QEvent.Type.Quit)) is False
    app.removeEventFilter(guard)
    services.shutdown()
