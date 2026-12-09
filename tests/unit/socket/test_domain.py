"""Domain tests: endpoint validation, loopback detection, messages and states."""

from __future__ import annotations

import pytest

from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.errors import EndpointError
from egt.tools.socket.domain.message import Direction, NetMessage
from egt.tools.socket.domain.mode import NetMode
from egt.tools.socket.domain.state import NetState


class TestEndpoint:
    def test_accepts_a_normal_host_and_port(self) -> None:
        endpoint = Endpoint("example.test", 9000)
        assert (endpoint.host, endpoint.port) == ("example.test", 9000)
        assert str(endpoint) == "example.test:9000"

    @pytest.mark.parametrize("port", [1, 80, 65_535])
    def test_accepts_the_port_range(self, port: int) -> None:
        assert Endpoint("127.0.0.1", port).port == port

    @pytest.mark.parametrize("port", [0, -1, 65_536, 100_000])
    def test_rejects_out_of_range_ports(self, port: int) -> None:
        with pytest.raises(EndpointError, match="1–65535"):
            Endpoint("127.0.0.1", port)

    @pytest.mark.parametrize("port", ["9000", 9000.0, True])
    def test_rejects_a_non_integer_port(self, port: object) -> None:
        with pytest.raises(EndpointError, match="整数"):
            Endpoint("127.0.0.1", port)  # type: ignore[arg-type]

    @pytest.mark.parametrize("host", ["", "   ", "  127.0.0.1", "127.0.0.1 ", "local host"])
    def test_rejects_blank_or_whitespace_hosts(self, host: str) -> None:
        with pytest.raises(EndpointError):
            Endpoint(host, 9000)

    def test_rejects_a_non_string_host(self) -> None:
        with pytest.raises(EndpointError, match="字符串"):
            Endpoint(127, 9000)  # type: ignore[arg-type]

    @pytest.mark.parametrize(
        "host",
        [
            "127.0.0.1",
            "127.1.2.3",
            "localhost",
            "LOCALHOST",
            "app.localhost",
            "::1",
            "0:0:0:0:0:0:0:1",
        ],
    )
    def test_recognises_loopback_hosts(self, host: str) -> None:
        assert Endpoint(host, 9000).is_loopback is True

    @pytest.mark.parametrize("host", ["192.168.1.10", "0.0.0.0", "example.test", "::2", "10.0.0.1"])
    def test_non_loopback_hosts_are_not_loopback(self, host: str) -> None:
        assert Endpoint(host, 9000).is_loopback is False

    def test_ipv6_literals_are_bracketed_in_text(self) -> None:
        assert str(Endpoint("::1", 9000)) == "[::1]:9000"
        assert Endpoint("::1", 9000).is_ipv6_literal is True
        assert Endpoint("127.0.0.1", 9000).is_ipv6_literal is False


class TestMessage:
    def test_text_and_hex_are_rendered_from_the_same_bytes(self) -> None:
        message = NetMessage(Direction.RX, 1, b"hi\xff")
        assert message.text == "hi\ufffd"
        assert message.hex == "68 69 FF"
        assert message.size == 3

    def test_bytearray_is_copied_to_bytes(self) -> None:
        source = bytearray(b"abc")
        message = NetMessage(Direction.TX, 2, source)
        source[0] = ord("z")
        assert message.data == b"abc"

    def test_system_notice_is_utf8(self) -> None:
        message = NetMessage.system("已连接", 3)
        assert message.direction is Direction.SYS
        assert message.text == "已连接"

    def test_direction_labels(self) -> None:
        assert [direction.label for direction in Direction] == ["RX", "TX", "SYS"]

    @pytest.mark.parametrize("timestamp", [-1])
    def test_negative_timestamp_is_refused(self, timestamp: int) -> None:
        with pytest.raises(ValueError):
            NetMessage(Direction.RX, timestamp, b"x")

    def test_payload_must_be_bytes_like(self) -> None:
        with pytest.raises(TypeError):
            NetMessage(Direction.RX, 0, "text")  # type: ignore[arg-type]


class TestStateAndMode:
    def test_state_labels_and_flags(self) -> None:
        assert NetState.IDLE.is_active is False
        assert NetState.CONNECTING.is_active is True
        assert NetState.CONNECTED.can_send is True
        assert NetState.LISTENING.can_send is False
        assert NetState.IDLE.label == "未连接"

    def test_mode_labels_and_action_labels(self) -> None:
        assert NetMode.TCP_CLIENT.label == "TCP 客户端"
        assert NetMode.TCP_SERVER.action_label == "开始监听"
        assert NetMode.UDP.action_label == "绑定"
        assert NetMode.TCP_SERVER.is_server is True
        assert NetMode.TCP_CLIENT.binds is False
        assert NetMode.UDP.binds is True
