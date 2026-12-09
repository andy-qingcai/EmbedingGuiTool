"""Control-block layout: signature scan, 32/64-bit pointers, both descriptor flavours."""

from __future__ import annotations

from dataclasses import replace

import pytest

from egt.tools.rtt.domain.errors import RttLayoutError
from egt.tools.rtt.domain.layout import (
    BufferLayout,
    detect_control_block,
    find_control_block,
    parse_control_block,
    read_channel_name,
    resolve_channel_names,
)
from tests.unit.rtt.fakes import ChannelSpec, build_rtt_image


def _set(offset: int, data: bytes):
    """A mutation that overwrites ``data`` at ``offset`` in the raw block."""

    def mutate(raw: bytearray) -> None:
        raw[offset : offset + len(data)] = data

    return mutate


class TestSignature:
    def test_finds_the_signature_at_any_offset(self) -> None:
        blob = b"\x00junk\xff" + b"SEGGER RTT" + b"\x00" * 6 + b"\x00" * 32
        assert find_control_block(blob) == 6

    def test_missing_signature_is_none(self) -> None:
        assert find_control_block(b"SEGGER RT" + b"\x00" * 20) is None
        # NUL padding belongs to the field: a longer text is not a block.
        assert find_control_block(b"SEGGER RTT!" + b"\x00" * 20) is None

    def test_the_parsed_block_sits_where_the_scan_found_it(self) -> None:
        image, _ = build_rtt_image(
            up=(ChannelSpec("Terminal", 16),), prefix=7, size=0x400
        )
        blob = image.blob()
        offset = find_control_block(blob)
        assert offset == 7
        block = detect_control_block(blob[offset:], base_address=image.base + offset)
        assert block.address == image.base + 7
        # one simple descriptor (20 bytes on a 32-bit target), then the 16-byte ring
        assert block.up[0].data_address == image.base + 7 + 24 + 20
        assert block.up[0].name_address == image.base + 7 + 24 + 20 + 16


class TestParse:
    @pytest.mark.parametrize("pointer_size", [4, 8], ids=["32bit", "64bit"])
    def test_simple_layout_multi_channel(self, pointer_size: int) -> None:
        image, block = build_rtt_image(
            up=(ChannelSpec("Terminal", 64), ChannelSpec("SysView", 128)),
            down=(ChannelSpec("Input", 32),),
            pointer_size=pointer_size,
        )
        assert (block.pointer_size, block.buffer_layout) == (pointer_size, BufferLayout.SIMPLE)
        assert [channel.index for channel in block.up] == [0, 1]
        assert [channel.index for channel in block.down] == [0]
        assert [channel.size for channel in block.up] == [64, 128]
        assert block.down[0].size == 32
        # The simple layout has no data pointer: data follows the table, in order.
        table = 24 + 3 * (pointer_size + 16)
        assert block.up[0].data_address == image.base + table
        assert block.up[1].data_address == image.base + table + 64
        assert block.down[0].data_address == image.base + table + 64 + 128
        assert block.up[0].wr_off_address == image.base + 24 + pointer_size + 8
        assert block.up[0].rd_off_address == image.base + 24 + pointer_size + 12

    @pytest.mark.parametrize("pointer_size", [4, 8], ids=["32bit", "64bit"])
    def test_segger_layout_uses_the_data_pointer(self, pointer_size: int) -> None:
        image, block = build_rtt_image(
            up=(ChannelSpec("Terminal", 64),),
            down=(ChannelSpec("Input", 16),),
            pointer_size=pointer_size,
            buffer_layout=BufferLayout.SEGGER,
        )
        assert block.buffer_layout is BufferLayout.SEGGER
        table = 24 + 2 * (2 * pointer_size + 16)
        assert block.up[0].data_address == image.base + table
        assert block.down[0].data_address == image.base + table + 64
        assert block.up[0].size == 64

    def test_names_are_resolved_from_target_memory(self) -> None:
        image, block = build_rtt_image(
            up=(ChannelSpec("Terminal", 32), ChannelSpec("", 16)),
            down=(ChannelSpec("Input", 16),),
        )
        named = resolve_channel_names(block, image)
        assert [channel.name for channel in named.up] == ["Terminal", ""]
        assert named.down[0].name == "Input"
        assert read_channel_name(image, named.up[0]) == "Terminal"

    def test_a_name_is_cut_at_the_nul_and_capped(self) -> None:
        image, block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        image.write(block.up[0].data_address, b"AB\x00CDEFGHIJ")
        unterminated = replace(block.up[0], name_address=block.up[0].data_address)
        assert read_channel_name(image, unterminated) == "AB"
        capped = replace(block.up[0], name_address=block.up[0].data_address + 3)
        assert read_channel_name(image, capped, limit=4) == "CDEF"

    def test_offsets_may_be_the_size_sentinel(self) -> None:
        # SEGGER's implementation can briefly expose WrOff == SizeOfBuffer.
        _image, block = build_rtt_image(
            up=(ChannelSpec("Terminal", 16, wr_off=16, rd_off=16),)
        )
        assert block.up[0].size == 16

    def test_channels_may_be_empty(self) -> None:
        _image, block = build_rtt_image()
        assert block.up == () and block.down == ()

    @pytest.mark.parametrize(
        "mutate",
        [
            pytest.param(_set(0, b"NOTSEGGER RTT\x00\x00"), id="no-signature"),
            pytest.param(_set(16, (999).to_bytes(4, "little")), id="too-many-up"),
            pytest.param(_set(28, (0).to_bytes(4, "little")), id="zero-size"),
            pytest.param(_set(32, (0xFF000000).to_bytes(4, "little")), id="flags-high-byte"),
            pytest.param(_set(36, (99).to_bytes(4, "little")), id="offset-past-size"),
        ],
    )
    def test_inconsistent_blocks_are_refused(self, mutate) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        data = bytearray(image.blob())
        mutate(data)
        with pytest.raises(RttLayoutError):
            parse_control_block(bytes(data), image.base)

    def test_a_truncated_block_is_refused(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        with pytest.raises(RttLayoutError):
            parse_control_block(image.blob()[:20], image.base)

    def test_zero_counters_are_a_valid_empty_block(self) -> None:
        image, _block = build_rtt_image(size=128)
        block = parse_control_block(image.blob()[:24], image.base)
        assert block.up == () and block.down == ()


class TestDetect:
    @pytest.mark.parametrize("pointer_size", [4, 8], ids=["32bit", "64bit"])
    @pytest.mark.parametrize(
        "flavour", [BufferLayout.SIMPLE, BufferLayout.SEGGER], ids=["simple", "segger"]
    )
    def test_auto_detection_finds_the_right_layout(
        self, pointer_size: int, flavour: BufferLayout
    ) -> None:
        image, _block = build_rtt_image(
            up=(ChannelSpec("Terminal", 32),), pointer_size=pointer_size, buffer_layout=flavour
        )
        block = detect_control_block(image.blob(), image.base)
        assert block.pointer_size == pointer_size
        assert block.buffer_layout is flavour

    def test_auto_detection_refuses_a_signature_with_a_broken_table(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        data = bytearray(image.blob())
        data[24 + 4 : 24 + 8] = (0).to_bytes(4, "little")  # simple Size = 0
        with pytest.raises(RttLayoutError):
            detect_control_block(bytes(data), image.base)

    def test_an_explicit_layout_is_not_second_guessed(self) -> None:
        image, _block = build_rtt_image(
            up=(ChannelSpec("Terminal", 16),), buffer_layout=BufferLayout.SEGGER
        )
        with pytest.raises(RttLayoutError):
            detect_control_block(image.blob(), image.base, buffer_layout=BufferLayout.SIMPLE)
