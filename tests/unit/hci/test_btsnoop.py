"""The btsnoop reader: header shapes, record fields, stats, damage reporting."""

from __future__ import annotations

import struct

import pytest

from egt.tools.hci.domain.btsnoop import (
    FILE_HEADER_BYTES,
    MAX_RECORD_BYTES,
    YEAR_ZERO_TO_UNIX_US,
    BtsnoopFormatError,
    BtsnoopLog,
    parse_btsnoop,
)
from tests.support import btsnoop_builder as build

CMD_RESET = build.command(0x0C03)
CMD_SCAN_ENABLE = build.command(0x200C, b"\x01\x00")
EVT_COMPLETE = build.event(0x0E, build.command_complete(0x0C03))
ACL_PACKET = build.acl(payload=b"\x1b\x01")


def parse_one() -> BtsnoopLog:
    return parse_btsnoop(build.btsnoop(build.record(CMD_RESET, timestamp_us=build.RAW_TS_US)))


class TestFileHeader:
    def test_a_plain_header_has_no_iso_time_and_records_follow_at_once(self) -> None:
        log = parse_one()
        assert log.header.version == 1
        assert log.header.datalink == 1002
        assert log.header.is_h4
        assert log.header.iso_timestamp_us is None
        assert len(log) == 1

    def test_the_optional_iso_time_is_detected_before_the_records(self) -> None:
        iso = YEAR_ZERO_TO_UNIX_US + 1_234_567
        data = build.btsnoop(build.record(CMD_RESET), iso_time_us=iso)
        log = parse_btsnoop(data)
        assert log.header.iso_timestamp_us == iso
        assert log.header.iso_timestamp_unix_us == 1_234_567
        assert len(log) == 1

    def test_a_file_with_only_the_iso_time_has_no_records(self) -> None:
        iso = YEAR_ZERO_TO_UNIX_US + 77
        log = parse_btsnoop(build.file_header(iso_time_us=iso))
        assert log.header.iso_timestamp_us == iso
        assert len(log) == 0
        assert log.error is None

    def test_another_datalink_is_shown_as_unknown_but_read_as_h4(self) -> None:
        data = build.btsnoop(build.record(CMD_RESET), datalink=1001)
        log = parse_btsnoop(data)
        assert log.header.datalink == 1001
        assert not log.header.is_h4
        assert "未知链路类型" in log.header.datalink_text
        assert len(log) == 1

    def test_a_bad_magic_is_refused_with_the_actual_bytes(self) -> None:
        data = b"not-btsn" + build.file_header()[8:]
        with pytest.raises(BtsnoopFormatError) as raised:
            parse_btsnoop(data)
        assert "不是 btsnoop 文件" in str(raised.value)

    def test_a_short_file_is_refused_before_its_magic(self) -> None:
        with pytest.raises(BtsnoopFormatError) as raised:
            parse_btsnoop(b"btsnoop")
        assert "文件太短" in str(raised.value)

    def test_an_unknown_version_is_refused(self) -> None:
        with pytest.raises(BtsnoopFormatError) as raised:
            parse_btsnoop(build.btsnoop(version=2))
        assert "不支持的 btsnoop 版本 2" in str(raised.value)

    def test_the_plain_header_length_is_16(self) -> None:
        assert len(build.file_header()) == FILE_HEADER_BYTES


class TestRecords:
    def test_every_field_is_read_big_endian(self) -> None:
        record = parse_one().record(0)
        assert record.index == 0
        assert record.original_length == len(CMD_RESET)
        assert record.included_length == len(CMD_RESET)
        assert record.packet_type == 0x01
        assert record.cumulative_drops == 0
        assert record.timestamp_us == build.RAW_TS_US
        assert record.unix_timestamp_us == build.UNIX_TS_US
        assert bytes(record.payload) == CMD_RESET

    def test_the_direction_is_flags_bit_0(self) -> None:
        data = build.btsnoop(
            build.record(CMD_RESET, sent=True),
            build.record(EVT_COMPLETE, sent=False),
        )
        log = parse_btsnoop(data)
        assert log.record(0).sent is True
        assert log.record(1).sent is False

    def test_flags_bit_1_marks_command_or_event(self) -> None:
        data = build.btsnoop(
            build.record(CMD_RESET),
            build.record(ACL_PACKET, command_or_event=False),
        )
        log = parse_btsnoop(data)
        assert log.record(0).command_or_event is True
        assert log.record(1).command_or_event is False

    def test_a_record_without_payload_has_no_packet_type(self) -> None:
        log = parse_btsnoop(build.btsnoop(build.record(b"")))
        assert log.record(0).packet_type is None
        assert log.record(0).included_length == 0

    def test_the_offsets_survive_a_later_record(self) -> None:
        log = parse_btsnoop(
            build.btsnoop(build.record(CMD_RESET), build.record(ACL_PACKET))
        )
        assert bytes(log.record(0).payload) == CMD_RESET
        assert bytes(log.record(1).payload) == ACL_PACKET

    def test_iterating_records_yields_them_in_order(self) -> None:
        log = parse_btsnoop(
            build.btsnoop(build.record(CMD_RESET), build.record(EVT_COMPLETE))
        )
        assert [record.index for record in log.records()] == [0, 1]

    def test_an_index_outside_the_log_raises(self) -> None:
        log = parse_one()
        with pytest.raises(IndexError):
            log.record(1)
        with pytest.raises(IndexError):
            log.record(-1)
        with pytest.raises(TypeError):
            log.record(True)  # type: ignore[arg-type]


class TestStats:
    def test_counts_and_time_range_cover_every_packet_type(self) -> None:
        data = build.btsnoop(
            build.record(CMD_RESET, timestamp_us=build.RAW_TS_US),
            build.record(EVT_COMPLETE, sent=True, timestamp_us=build.RAW_TS_US + 1_000),
            build.record(ACL_PACKET, timestamp_us=build.RAW_TS_US + 2_000),
            build.record(build.sco(payload=b"\x00" * 8), timestamp_us=build.RAW_TS_US + 3_000),
            build.record(build.iso(payload=b"\x00" * 4), timestamp_us=build.RAW_TS_US + 4_000),
            build.record(b"\x09unknown", timestamp_us=build.RAW_TS_US + 5_000),
        )
        stats = parse_btsnoop(data).stats
        assert stats.total == 6
        assert (stats.commands, stats.events, stats.acl, stats.sco, stats.iso, stats.unknown) == (
            1,
            1,
            1,
            1,
            1,
            1,
        )
        assert stats.first_timestamp_us == build.UNIX_TS_US
        assert stats.last_timestamp_us == build.UNIX_TS_US + 5_000

    def test_the_highest_cumulative_drop_count_is_reported(self) -> None:
        data = build.btsnoop(
            build.record(CMD_RESET, drops=0),
            build.record(EVT_COMPLETE, drops=5),
            build.record(ACL_PACKET, drops=3),
        )
        assert parse_btsnoop(data).stats.drops == 5

    def test_an_empty_log_has_no_time_range(self) -> None:
        stats = parse_btsnoop(build.file_header()).stats
        assert stats.total == 0
        assert stats.first_timestamp_us is None
        assert stats.last_timestamp_us is None


class TestDamage:
    def test_a_cut_final_record_keeps_the_records_before_it(self) -> None:
        full = build.btsnoop(build.record(CMD_RESET), build.record(EVT_COMPLETE))
        cut = full[:-3]
        log = parse_btsnoop(cut)
        assert len(log) == 1
        assert log.truncated
        assert log.error is not None
        assert "第 1 条记录不完整" in log.error
        assert "只剩" in log.error

    def test_a_header_without_enough_bytes_for_a_record_is_reported(self) -> None:
        data = build.file_header() + b"\x00" * 10
        log = parse_btsnoop(data)
        assert len(log) == 0
        assert log.error is not None
        assert "第 0 条记录不完整" in log.error

    def test_included_length_over_original_is_a_bad_record(self) -> None:
        header = struct.pack(">IIIIQ", 10, 20, 0, 0, build.RAW_TS_US)
        log = parse_btsnoop(build.file_header() + header + b"\x00" * 20)
        assert len(log) == 0
        assert log.error is not None
        assert "included_length=20" in log.error
        assert "original_length=10" in log.error

    def test_an_impossibly_long_record_is_reported_as_damage(self) -> None:
        header = struct.pack(">IIIIQ", MAX_RECORD_BYTES + 1, 0, 0, 0, build.RAW_TS_US)
        log = parse_btsnoop(build.file_header() + header)
        assert len(log) == 0
        assert log.error is not None
        assert "超过上限" in log.error

    def test_an_unknown_flag_bit_does_not_block_the_reader(self) -> None:
        data = build.btsnoop(build.record(CMD_RESET, extra_flags=0x80))
        log = parse_btsnoop(data)
        assert len(log) == 1
        assert log.record(0).flags & 0x80

    def test_a_plain_header_with_a_truncated_record_is_still_detected_as_no_iso_time(self) -> None:
        # 8 bytes after the header: not enough for a record, so the header is plain.
        data = build.file_header() + b"\x00" * 8
        log = parse_btsnoop(data)
        assert log.header.iso_timestamp_us is None
        assert log.error is not None


class TestProgress:
    def test_progress_is_reported_after_every_n_records(self) -> None:
        data = build.btsnoop(
            build.record(CMD_RESET),
            build.record(EVT_COMPLETE),
            build.record(ACL_PACKET),
        )
        calls: list[tuple[int, int]] = []
        parse_btsnoop(
            data,
            progress=lambda records, offset: calls.append((records, offset)),
            progress_every=1,
        )
        assert [records for records, _offset in calls] == [1, 2, 3]
        assert all(offset > FILE_HEADER_BYTES for _records, offset in calls)

    def test_progress_every_zero_still_reports(self) -> None:
        data = build.btsnoop(build.record(CMD_RESET))
        calls: list[int] = []
        parse_btsnoop(
            data,
            progress=lambda records, _offset: calls.append(records),
            progress_every=0,
        )
        assert calls == [1]
