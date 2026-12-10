"""SocketPane tests, driven by the fake api exactly like the module drives it."""

from __future__ import annotations

import weakref

import pytest
from PyQt6.QtCore import Qt

from egt.tools.socket.application.dtos import Direction, Endpoint, NetMode, NetState
from egt.tools.socket.presentation.render import DisplayFormat
from egt.tools.socket.presentation.view import DEFAULT_HOST, DEFAULT_PORT, SocketPane
from tests.gui.socket.fake_api import FakeNetApi

pytestmark = pytest.mark.gui


class Wire:
    """What the module's bridge does, without its queue: events straight into the pane."""

    def __init__(self, pane: SocketPane) -> None:
        self._pane = weakref.ref(pane)  # do not keep the widget alive in a cycle

    def on_message(self, message) -> None:  # noqa: ANN001 - NetListener
        pane = self._pane()
        if pane is not None:
            pane.apply_message(message)

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - NetListener
        pane = self._pane()
        if pane is not None:
            pane.apply_snapshot(snapshot)


def make_pane(qtbot, api: FakeNetApi | None = None) -> tuple[SocketPane, FakeNetApi]:
    api = api or FakeNetApi()
    pane = SocketPane(api)
    qtbot.addWidget(pane)
    pane.resize(900, 620)
    api.subscribe(Wire(pane))
    return pane, api


def select_mode(pane: SocketPane, mode: NetMode) -> None:
    pane.mode_combo.setCurrentIndex(pane.mode_combo.findData(mode))


def connect(pane: SocketPane, api: FakeNetApi) -> None:
    if api.state is NetState.IDLE:
        pane.action_button.click()


class TestDefaults:
    def test_defaults_are_loopback_and_port_9000(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert pane.host_edit.text() == DEFAULT_HOST
        assert pane.port_spin.value() == DEFAULT_PORT
        assert pane.mode_combo.currentData() is NetMode.TCP_CLIENT
        assert pane.action_button.text() == "连接"
        assert pane.badge.text() == "未连接"
        assert pane.send_button.isEnabled() is False
        assert pane.new_button.isEnabled() is False  # no callback: nowhere to open

    def test_new_connection_button_invokes_the_callback(self, qtbot) -> None:
        opened: list[bool] = []
        pane = SocketPane(FakeNetApi(), on_new_connection=lambda: opened.append(True))
        qtbot.addWidget(pane)
        assert pane.new_button.isEnabled() is True
        pane.new_button.click()
        assert opened == [True]

    def test_a_failing_new_connection_callback_is_reported_in_the_pane(self, qtbot) -> None:
        def explode() -> None:
            raise RuntimeError("no room")

        pane = SocketPane(FakeNetApi(), on_new_connection=explode)
        qtbot.addWidget(pane)
        pane.new_button.click()  # must not escape the slot
        assert "新建连接失败" in pane.error_label.text()

    def test_mode_switch_updates_the_action_label(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        select_mode(pane, NetMode.TCP_SERVER)
        assert pane.action_button.text() == "开始监听"
        select_mode(pane, NetMode.UDP)
        assert pane.action_button.text() == "绑定"


class TestConnecting:
    def test_connect_calls_the_facade_and_shows_connected(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.action_button.click()
        assert api.requests == ["connect"]
        assert pane.badge.text() == "已连接"
        assert pane.send_button.isEnabled() is True
        assert pane.mode_combo.isEnabled() is False

    def test_connecting_is_visible_before_the_worker_finishes(self, qtbot) -> None:
        api = FakeNetApi(auto_complete=False)
        pane, api = make_pane(qtbot, api)
        pane.action_button.click()
        assert pane.badge.text() == "连接中…"
        assert pane.disconnect_button.isEnabled() is True
        api.finish_open()
        assert pane.badge.text() == "已连接"

    def test_an_async_failure_is_shown(self, qtbot) -> None:
        api = FakeNetApi(auto_complete=False)
        pane, api = make_pane(qtbot, api)
        pane.action_button.click()
        api.fail_open("连接被拒绝")
        assert pane.badge.text() == "失败"
        assert "连接被拒绝" in pane.error_label.text()
        assert pane.send_button.isEnabled() is False

    def test_a_sync_refusal_is_reported_and_does_not_escape(self, qtbot) -> None:
        pane, api = make_pane(qtbot)

        def refuse(_endpoint) -> None:  # noqa: ANN001
            raise RuntimeError("refused by the fake")

        api.connect = refuse  # type: ignore[method-assign]
        pane.action_button.click()
        assert "refused by the fake" in pane.error_label.text()
        assert pane.badge.text() == "未连接"


class TestServerAndUdp:
    def test_server_listen_requires_loopback(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        select_mode(pane, NetMode.TCP_SERVER)
        pane.host_edit.setText("192.168.1.10")
        pane.action_button.click()
        assert "回环" in pane.error_label.text()
        assert "connect" not in api.requests
        assert api.state is NetState.IDLE

    def test_server_listen_on_loopback(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        select_mode(pane, NetMode.TCP_SERVER)
        pane.action_button.click()
        assert api.requests == ["listen"]
        assert pane.badge.text() == "监听中"
        assert pane.send_button.isEnabled() is False

    def test_udp_bind_shows_its_own_badge(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        select_mode(pane, NetMode.UDP)
        pane.action_button.click()
        assert api.requests == ["bind"]
        assert pane.badge.text() == "UDP 已绑定"

    def test_udp_requires_loopback_too(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        select_mode(pane, NetMode.UDP)
        pane.host_edit.setText("example.test")
        pane.action_button.click()
        assert "回环" in pane.error_label.text()
        assert "connect" not in api.requests
        assert api.state is NetState.IDLE

    def test_disconnect_is_forwarded(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.disconnect_button.click()
        assert "disconnect" in api.requests
        assert pane.badge.text() == "未连接"


class TestSending:
    def test_text_send_appends_the_line_ending(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.send_edit.setPlainText("hi")
        pane.ending_combo.setCurrentIndex(1)
        pane.send_button.click()
        assert api.sent == [b"hi\n"]

    def test_hex_send_parses_tolerant_hex(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.send_format_combo.setCurrentIndex(1)
        pane.send_edit.setPlainText("01 a0, 0xFF")
        pane.ending_combo.setCurrentIndex(0)
        pane.send_button.click()
        assert api.sent == [b"\x01\xa0\xff"]

    def test_hex_send_can_carry_crlf(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.send_format_combo.setCurrentIndex(1)
        pane.send_edit.setPlainText("41")
        pane.ending_combo.setCurrentIndex(2)
        pane.send_button.click()
        assert api.sent == [b"A\r\n"]

    def test_invalid_hex_is_reported_and_nothing_is_sent(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.send_format_combo.setCurrentIndex(1)
        pane.send_edit.setPlainText("0G")
        pane.send_button.click()
        assert "HEX" in pane.error_label.text()
        assert api.sent == []

    def test_an_empty_payload_is_reported(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.send_edit.setPlainText("")
        pane.ending_combo.setCurrentIndex(0)
        pane.send_button.click()
        assert "为空" in pane.error_label.text()
        assert api.sent == []

    def test_a_send_failure_does_not_escape_the_slot(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)

        def broken(_data) -> None:  # noqa: ANN001
            raise RuntimeError("socket is gone")

        api.send = broken  # type: ignore[method-assign]
        pane.send_edit.setPlainText("hi")
        pane.send_button.click()
        assert "socket is gone" in pane.error_label.text()

    def test_tx_lines_appear_in_the_log(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        pane.send_edit.setPlainText("hello")
        pane.send_button.click()
        assert "TX  hello" in pane.receive_view.toPlainText()


class TestRendering:
    def test_text_hex_and_mixed_can_be_switched(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        api.emit(Direction.RX, b"AB")
        assert "RX  AB" in pane.receive_view.toPlainText()
        pane.set_display_format(DisplayFormat.HEX)
        assert "41 42" in pane.receive_view.toPlainText()
        pane.set_display_format(DisplayFormat.MIXED)
        text = pane.receive_view.toPlainText()
        assert "AB" in text and "41 42" in text

    def test_timestamps_can_be_switched_off(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        api.emit(Direction.RX, b"AB")
        assert "[" in pane.receive_view.toPlainText()
        pane.timestamp_checkbox.setChecked(False)
        assert "[" not in pane.receive_view.toPlainText()

    def test_system_notices_are_text_in_every_format(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        api.emit_system("已连接")
        pane.set_display_format(DisplayFormat.HEX)
        assert "SYS 已连接" in pane.receive_view.toPlainText()

    def test_clear_empties_the_log_and_later_lines_still_show(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        api.emit(Direction.RX, b"one")
        api.emit(Direction.RX, b"two")
        pane.clear_button.click()
        assert pane.receive_view.toPlainText() == ""
        api.emit(Direction.RX, b"three")
        assert "three" in pane.receive_view.toPlainText()

    def test_overflow_is_marked_in_the_log(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.show_overflow(4)
        assert "丢失 4 条显示事件" in pane.receive_view.toPlainText()

    def test_status_line_counts_bytes_and_names_the_endpoint(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect(pane, api)
        api.emit(Direction.RX, b"abc")
        status = pane.status_label.text()
        assert "RX 3 B" in status
        assert "127.0.0.1:9000" in status
        assert "TCP 客户端" in status

    def test_auto_scroll_can_be_switched_off_without_error(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.auto_scroll_checkbox.setChecked(False)
        for index in range(20):
            api.emit(Direction.RX, f"line {index}".encode())
        assert "line 19" in pane.receive_view.toPlainText()
        pane.auto_scroll_checkbox.setChecked(True)


class TestStateWithoutTraffic:
    def test_a_seeded_snapshot_restores_the_controls(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        endpoint = Endpoint("127.0.0.1", 9100)
        api.seed(
            state=NetState.CONNECTED,
            mode=NetMode.TCP_CLIENT,
            endpoint=endpoint,
            rx_bytes=12,
            tx_bytes=34,
        )
        assert pane.host_edit.text() == "127.0.0.1"
        assert pane.port_spin.value() == 9100
        assert pane.send_button.isEnabled() is True
        assert "RX 12 B" in pane.status_label.text()
        assert "TX 34 B" in pane.status_label.text()

    def test_initial_snapshot_from_the_module_is_applied(self, qtbot) -> None:
        api = FakeNetApi()
        api.seed(
            state=NetState.LISTENING,
            mode=NetMode.TCP_SERVER,
            endpoint=Endpoint("127.0.0.1", 9200),
        )
        pane, _ = make_pane(qtbot, api)
        pane.apply_snapshot(api.snapshot())
        assert pane.badge.text() == "监听中"
        select_mode(pane, NetMode.TCP_SERVER)
        assert pane.disconnect_button.isEnabled() is True

    def test_the_badge_is_centred(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert pane.badge.alignment() & Qt.AlignmentFlag.AlignCenter
