"""Ring-buffer arithmetic: empty/full, wrap, read offsets and down writes."""

from __future__ import annotations

import pytest

from egt.tools.rtt.domain.errors import RttBufferError
from egt.tools.rtt.domain.ring import (
    DownWrite,
    free_bytes,
    read_up_buffer,
    used_bytes,
    write_down_buffer,
    write_rd_off,
    write_wr_off,
)
from tests.unit.rtt.fakes import ChannelSpec, build_rtt_image


def _up(size: int, *, wr: int = 0, rd: int = 0):
    image, block = build_rtt_image(
        up=(ChannelSpec("Terminal", size, wr_off=wr, rd_off=rd),)
    )
    return image, block.up[0]


def _down(size: int, *, wr: int = 0, rd: int = 0):
    image, block = build_rtt_image(
        down=(ChannelSpec("Input", size, wr_off=wr, rd_off=rd),)
    )
    return image, block.down[0]


class TestArithmetic:
    def test_empty_means_equal_offsets(self) -> None:
        assert used_bytes(16, 5, 5) == 0
        assert free_bytes(16, 5, 5) == 15  # one byte is reserved

    def test_wrap_and_the_size_sentinel(self) -> None:
        assert used_bytes(16, 2, 14) == 4
        assert used_bytes(16, 16, 0) == 0  # target briefly exposes Size
        assert free_bytes(16, 15, 0) == 0  # 15 bytes used, full by the reserve rule

    def test_zero_size_is_refused(self) -> None:
        with pytest.raises(RttBufferError):
            used_bytes(0, 0, 0)


class TestReadUp:
    def test_empty_buffer_reads_nothing_and_keeps_the_offset(self) -> None:
        image, channel = _up(16, wr=4, rd=4)
        result = read_up_buffer(channel, image)
        assert result.data == b""
        assert (result.rd_off, result.wr_off) == (4, 4)

    def test_reads_without_wrapping(self) -> None:
        image, channel = _up(16)
        image.write(channel.data_address, b"hello")
        image.set_u32(channel.wr_off_address, 5)
        result = read_up_buffer(channel, image)
        assert result.data == b"hello"
        assert result.rd_off == 5
        # Reading does not consume by itself: the caller commits the offset.
        assert image.u32(channel.rd_off_address) == 0

    def test_reads_across_the_wrap(self) -> None:
        image, channel = _up(8)
        image.write(channel.data_address, b"abcdefgh")
        image.set_u32(channel.rd_off_address, 6)
        image.set_u32(channel.wr_off_address, 2)  # bytes 6,7,0,1
        result = read_up_buffer(channel, image)
        assert result.data == b"ghab"
        assert result.rd_off == 2

    def test_a_full_buffer_reads_all_but_the_reserved_byte(self) -> None:
        image, channel = _up(8, wr=7, rd=0)  # 7 used, 0 free: as full as RTT gets
        image.write(channel.data_address, b"abcdefg")
        result = read_up_buffer(channel, image)
        assert result.data == b"abcdefg"
        assert result.rd_off == 7
        assert image.u32(channel.wr_off_address) == 7

    def test_max_bytes_caps_one_poll(self) -> None:
        image, channel = _up(16)
        image.write(channel.data_address, b"0123456789")
        image.set_u32(channel.wr_off_address, 10)
        result = read_up_buffer(channel, image, max_bytes=4)
        assert result.data == b"0123"
        assert result.rd_off == 4
        # The rest waits for the next poll.
        assert read_up_buffer(channel, image).data == b"0123456789"

    def test_a_short_read_advances_only_by_the_bytes_that_arrived(self) -> None:
        image, channel = _up(16)
        image.write(channel.data_address, b"abc")
        image.set_u32(channel.wr_off_address, 10)
        # Cut the image right after the data: the read returns 3 of 10 bytes.
        image.truncate(channel.data_address - image.base + 3)
        result = read_up_buffer(channel, image)
        assert result.data == b"abc"
        assert result.rd_off == 3

    def test_the_wrong_direction_is_refused(self) -> None:
        _image, channel = _down(8)
        image, _ = _up(8)
        with pytest.raises(RttBufferError):
            read_up_buffer(channel, image)
        with pytest.raises(ValueError):
            read_up_buffer(_up(8)[1], _up(8)[0], max_bytes=-1)

    def test_committing_the_read_offset(self) -> None:
        image, channel = _up(16)
        image.write(channel.data_address, b"xy")
        image.set_u32(channel.wr_off_address, 2)
        result = read_up_buffer(channel, image)
        write_rd_off(channel, image, result.rd_off)
        assert image.u32(channel.rd_off_address) == 2
        assert read_up_buffer(channel, image).data == b""


class TestWriteDown:
    def test_writes_and_advances_wr_off(self) -> None:
        image, channel = _down(16)
        result = write_down_buffer(channel, image, image, b"cmd")
        assert result == DownWrite(requested=3, written=3, wr_off=3, rd_off=0, size=16)
        assert image.read(channel.data_address, 3) == b"cmd"
        assert image.u32(channel.wr_off_address) == 3
        assert not result.truncated

    def test_writes_across_the_wrap(self) -> None:
        image, channel = _down(8, wr=6, rd=6)
        result = write_down_buffer(channel, image, image, b"abcd")
        assert result.written == 4
        assert result.wr_off == 2
        assert image.read(channel.data_address + 6, 2) == b"ab"
        assert image.read(channel.data_address, 2) == b"cd"

    def test_a_full_buffer_takes_nothing(self) -> None:
        image, channel = _down(8, wr=6, rd=7)  # 7 bytes used, 0 free
        result = write_down_buffer(channel, image, image, b"x")
        assert (result.written, result.wr_off) == (0, 6)
        assert result.truncated
        assert image.u32(channel.wr_off_address) == 6

    def test_partial_write_reports_what_fit(self) -> None:
        image, channel = _down(8, wr=0, rd=0)  # 7 free
        result = write_down_buffer(channel, image, image, b"1234567890")
        assert (result.written, result.wr_off) == (7, 7)
        assert image.read(channel.data_address, 7) == b"1234567"
        assert result.truncated

    def test_empty_data_is_a_caller_defect(self) -> None:
        image, channel = _down(8)
        with pytest.raises(ValueError):
            write_down_buffer(channel, image, image, b"")

    def test_the_wrong_direction_is_refused(self) -> None:
        image, channel = _up(8)
        with pytest.raises(RttBufferError):
            write_down_buffer(channel, image, image, b"x")

    def test_wr_off_helper_wraps(self) -> None:
        image, channel = _down(8)
        write_wr_off(channel, image, 11)
        assert image.u32(channel.wr_off_address) == 3
