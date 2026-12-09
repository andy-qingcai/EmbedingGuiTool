"""The HCI decoder: commands, events, LE meta, ACL/SCO/ISO, malformed packets."""

from __future__ import annotations

import pytest

from egt.tools.hci.domain.hci import (
    COMMAND_NAMES,
    EVENT_NAMES,
    LE_SUBEVENT_NAMES,
    PacketKind,
    decode_packet,
    kind_of,
    status_text,
)
from tests.support import btsnoop_builder as build


def fields_of(decoded) -> dict[str, str]:  # noqa: ANN001 - DecodedPacket
    return dict(decoded.fields)


class TestCommands:
    def test_a_known_command_names_itself_and_keeps_ogf_ocf(self) -> None:
        decoded = decode_packet(build.command(0x0C03))
        assert decoded.kind is PacketKind.COMMAND
        assert decoded.opcode == 0x0C03
        assert "Reset" in decoded.summary
        assert "0x0c03" in decoded.summary
        fields = fields_of(decoded)
        assert fields["OGF"] == "0x03"
        assert fields["OCF"] == "0x003"
        assert fields["命令"] == "Reset"
        assert fields["参数"] == "（空）"

    def test_an_unknown_command_shows_ogf_and_ocf(self) -> None:
        decoded = decode_packet(build.command(0xFC01, b"\xaa\xbb"))
        assert decoded.kind is PacketKind.COMMAND
        assert "OGF 0x3f OCF 0x001" in decoded.summary
        fields = fields_of(decoded)
        assert fields["命令"] == "未知"
        assert fields["参数"] == "aa bb"

    def test_le_scan_enable_is_known(self) -> None:
        decoded = decode_packet(build.command(0x200C, b"\x01\x00"))
        assert "LE Set Scan Enable" in decoded.summary
        assert decoded.opcode == 0x200C

    def test_parameters_that_are_shorter_than_declared_are_reported(self) -> None:
        decoded = decode_packet(b"\x01\x03\x0c\x04\x00")
        assert "参数不完整" in decoded.summary
        assert "声明 4 字节，实际 1 字节" in decoded.summary

    def test_a_command_too_short_for_an_opcode_does_not_raise(self) -> None:
        decoded = decode_packet(b"\x01\x03")
        assert decoded.kind is PacketKind.COMMAND
        assert "太短" in decoded.summary


class TestEvents:
    def test_command_complete_resolves_the_opcode_and_status(self) -> None:
        packet = build.event(0x0E, build.command_complete(0x0C03, status=0))
        decoded = decode_packet(packet)
        assert decoded.kind is PacketKind.EVENT
        assert decoded.event_code == 0x0E
        assert decoded.opcode == 0x0C03
        assert decoded.status == 0
        assert "Command Complete" in decoded.summary
        assert "成功" in decoded.summary
        assert "Reset" in decoded.summary
        fields = fields_of(decoded)
        assert fields["状态"] == "成功（0x00）"

    def test_command_complete_with_a_failure_status(self) -> None:
        packet = build.event(0x0E, build.command_complete(0x200C, status=0x0C))
        decoded = decode_packet(packet)
        assert decoded.status == 0x0C
        assert "0x0c" in decoded.summary

    def test_command_status_carries_status_and_opcode(self) -> None:
        packet = build.event(0x0F, build.command_status(0x200C, status=0x01))
        decoded = decode_packet(packet)
        assert decoded.event_code == 0x0F
        assert decoded.status == 0x01
        assert decoded.opcode == 0x200C
        assert "Command Status" in decoded.summary
        assert "Unknown HCI Command" in decoded.summary

    def test_disconnect_complete_shows_handle_and_reason(self) -> None:
        packet = build.event(0x05, build.disconnect_complete(handle=0x0042, reason=0x13))
        decoded = decode_packet(packet)
        assert "handle 0x0042" in decoded.summary
        assert "Connection Terminated due to Low Resources" in decoded.summary

    def test_connection_complete_shows_the_reversed_address(self) -> None:
        packet = build.event(0x03, build.connection_complete(address=b"\x01\x02\x03\x04\x05\x06"))
        decoded = decode_packet(packet)
        assert decoded.address == "06:05:04:03:02:01"
        assert decoded.status == 0
        assert "06:05:04:03:02:01" in decoded.summary

    def test_number_of_completed_packets_lists_handles_and_counts(self) -> None:
        packet = build.event(0x13, build.completed_packets([(0x0040, 3), (0x0041, 1)]))
        decoded = decode_packet(packet)
        assert "handle 0x0040 × 3" in decoded.summary
        assert "handle 0x0041 × 1" in decoded.summary

    def test_an_unknown_event_shows_its_code(self) -> None:
        decoded = decode_packet(build.event(0x7F, b"\x00"))
        assert decoded.event_code == 0x7F
        assert "未知事件 0x7f" in decoded.summary

    def test_an_event_too_short_for_its_code_does_not_raise(self) -> None:
        decoded = decode_packet(b"\x04")
        assert decoded.kind is PacketKind.EVENT
        assert "太短" in decoded.summary


class TestLeMeta:
    def test_an_advertising_report_names_the_subevent_and_address(self) -> None:
        packet = build.event(
            0x3E,
            build.le_advertising_report(b"\x01\x02\x03\x04\x05\x06", reports=2),
        )
        decoded = decode_packet(packet)
        assert decoded.subevent == 0x02
        assert "LE Advertising Report" in decoded.summary
        assert decoded.address == "06:05:04:03:02:01"
        assert "广播 2 个" in decoded.summary

    def test_a_le_connection_complete_shows_status_and_peer(self) -> None:
        packet = build.event(0x3E, build.le_connection_complete(handle=0x0044))
        decoded = decode_packet(packet)
        assert decoded.subevent == 0x01
        assert decoded.status == 0
        assert "LE Connection Complete" in decoded.summary
        assert decoded.address == "0F:0E:0D:0C:0B:0A"
        assert "handle 0x0044" in decoded.summary

    def test_an_unknown_le_subevent_stays_readable(self) -> None:
        decoded = decode_packet(build.event(0x3E, b"\x7f\x00"))
        assert decoded.subevent == 0x7F
        assert "未知子事件 0x7f" in decoded.summary

    def test_le_meta_without_a_subevent_does_not_raise(self) -> None:
        decoded = decode_packet(build.event(0x3E))
        assert "缺少子事件码" in decoded.summary


class TestDataPackets:
    def test_acl_shows_handle_pb_bc_and_l2cap(self) -> None:
        decoded = decode_packet(build.acl(handle=0x0040, payload=b"\x1b\x01", cid=0x0004, pb=2))
        assert decoded.kind is PacketKind.ACL
        assert "handle 0x0040" in decoded.summary
        assert "PB 2" in decoded.summary
        assert "CID 0x0004" in decoded.summary
        assert "ATT" in decoded.summary
        fields = fields_of(decoded)
        assert fields["L2CAP 长度"] == "2"
        assert fields["L2CAP payload"] == "1b 01"

    def test_acl_without_a_full_l2cap_header_is_reported(self) -> None:
        decoded = decode_packet(b"\x02" + b"\x40\x00\x02\x00" + b"\xaa\xbb")
        assert "不足 L2CAP 头" in decoded.summary

    def test_acl_too_short_does_not_raise(self) -> None:
        decoded = decode_packet(b"\x02\x40")
        assert decoded.kind is PacketKind.ACL
        assert "太短" in decoded.summary

    def test_sco_shows_handle_and_length(self) -> None:
        decoded = decode_packet(build.sco(handle=0x0041, payload=b"\x00" * 12))
        assert decoded.kind is PacketKind.SCO
        assert "handle 0x0041" in decoded.summary
        assert "12 字节" in decoded.summary

    def test_iso_shows_handle_pb_and_length(self) -> None:
        decoded = decode_packet(build.iso(handle=0x0042, payload=b"\x00" * 20, pb=1))
        assert decoded.kind is PacketKind.ISO
        assert "handle 0x0042" in decoded.summary
        assert "PB 1" in decoded.summary
        assert "20 字节" in decoded.summary

    def test_an_unknown_h4_type_is_described(self) -> None:
        decoded = decode_packet(b"\x09\x01\x02")
        assert decoded.kind is PacketKind.UNKNOWN
        assert "未知 H4 包类型 0x09" in decoded.summary

    def test_an_empty_packet_is_described(self) -> None:
        decoded = decode_packet(b"")
        assert decoded.kind is PacketKind.UNKNOWN
        assert "空记录" in decoded.summary


class TestRobustness:
    @pytest.mark.parametrize("length", range(0, 8))
    @pytest.mark.parametrize("packet_type", range(0, 32))
    def test_short_or_unknown_packets_never_raise(self, packet_type: int, length: int) -> None:
        decode_packet(bytes([packet_type]) + b"\x00" * length)

    def test_every_table_entry_is_decodable(self) -> None:
        for opcode in COMMAND_NAMES:
            decoded = decode_packet(build.command(opcode))
            assert decoded.opcode == opcode
        for code in EVENT_NAMES:
            decoded = decode_packet(build.event(code))
            assert decoded.event_code == code
        for subevent in LE_SUBEVENT_NAMES:
            decoded = decode_packet(build.event(0x3E, bytes([subevent])))
            assert decoded.subevent == subevent

    def test_kind_of_every_h4_type(self) -> None:
        assert kind_of(0x01) is PacketKind.COMMAND
        assert kind_of(0x02) is PacketKind.ACL
        assert kind_of(0x03) is PacketKind.SCO
        assert kind_of(0x04) is PacketKind.EVENT
        assert kind_of(0x05) is PacketKind.ISO
        assert kind_of(None) is PacketKind.UNKNOWN
        assert kind_of(0x7F) is PacketKind.UNKNOWN

    def test_status_text_names_success_and_keeps_unknown_codes(self) -> None:
        assert status_text(0x00) == "成功（0x00）"
        assert "Connection Timeout" in status_text(0x08)
        assert status_text(0x1F) == "未知状态 0x1f"
