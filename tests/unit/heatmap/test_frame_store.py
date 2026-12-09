"""FrameStore: the newest frames in order, bounded by a number of frames and by bytes; what it
gave up is counted and nothing is ever handed out that it does not hold."""

from __future__ import annotations

import pytest

from egt.tools.heatmap.domain.errors import StoreError
from egt.tools.heatmap.domain.frame_store import MAX_FRAME_BYTES, FrameStore, StoredFrame


class TestAppend:
    def test_frames_keep_their_order_and_are_numbered_from_zero(self) -> None:
        store = FrameStore()
        first = store.append(10, b"\x01")
        second = store.append(20, b"\x02\x02")
        assert first == StoredFrame(0, 10, b"\x01", after_gap=False)
        assert second == StoredFrame(1, 20, b"\x02\x02", after_gap=False)
        assert (store.count, store.total, store.bytes, store.dropped_frames) == (2, 2, 3, 0)

    def test_a_frame_after_a_hole_says_so(self) -> None:
        store = FrameStore()
        store.append(1, b"\x01", after_gap=True)
        assert store.latest is not None and store.latest.after_gap is True

    def test_the_values_are_copied_so_nobody_can_change_history(self) -> None:
        store = FrameStore()
        mutable = bytearray(b"\x01\x02")
        frame = store.append(1, mutable)  # type: ignore[arg-type] - the store must copy
        mutable[0] = 9
        assert frame.data == b"\x01\x02"
        stored = store.frame(0)
        assert stored is not None and stored.data == b"\x01\x02"

    def test_an_empty_history_has_no_latest_frame(self) -> None:
        store = FrameStore()
        assert store.latest is None and store.first_index == store.total == 0


class TestLimits:
    def test_past_the_frame_limit_the_oldest_frames_go(self) -> None:
        store = FrameStore(max_frames=2)
        for index in range(4):
            store.append(index, bytes([index]))
        assert (store.first_index, store.count, store.total, store.dropped_frames) == (2, 2, 4, 2)
        assert [store.frame(index) for index in range(4)] == [
            None,
            None,
            StoredFrame(2, 2, b"\x02", after_gap=False),
            StoredFrame(3, 3, b"\x03", after_gap=False),
        ]

    def test_past_the_byte_limit_the_oldest_frames_go(self) -> None:
        store = FrameStore(max_bytes=MAX_FRAME_BYTES)
        size = 40_000
        store.append(1, b"\x01" * size)
        store.append(2, b"\x02" * size)
        assert (store.first_index, store.count, store.bytes, store.dropped_frames) == (
            1,
            1,
            size,
            1,
        )
        store.append(3, b"\x03" * 10)
        assert (store.first_index, store.count, store.bytes) == (1, 2, size + 10)

    def test_whichever_limit_comes_first_applies(self) -> None:
        by_frames = FrameStore(max_frames=3, max_bytes=MAX_FRAME_BYTES)
        for index in range(5):
            by_frames.append(index, b"\x01" * 10)
        assert (by_frames.first_index, by_frames.count) == (2, 3)
        by_bytes = FrameStore(max_frames=1_000, max_bytes=MAX_FRAME_BYTES)
        for index in range(4):
            by_bytes.append(index, b"\x01" * 20_000)
        assert (by_bytes.first_index, by_bytes.count, by_bytes.bytes) == (1, 3, 60_000)

    def test_the_defaults_are_the_documented_ones(self) -> None:
        store = FrameStore()
        assert store._max_frames == 10_000 and store._max_bytes == 64 << 20  # noqa: SLF001

    def test_one_frame_always_fits_even_at_the_maximum_size(self) -> None:
        store = FrameStore(max_frames=1, max_bytes=MAX_FRAME_BYTES)
        store.append(1, b"\x01" * MAX_FRAME_BYTES)
        assert store.count == 1 and store.dropped_frames == 0


class TestRead:
    def test_a_frame_that_is_not_held_is_none(self) -> None:
        store = FrameStore(max_frames=1)
        store.append(1, b"\x01")
        assert store.frame(-1) is None  # before the stream
        assert store.frame(1) is None  # not arrived yet
        store.append(2, b"\x02")
        assert store.frame(0) is None  # evicted
        assert store.frame(1) == StoredFrame(1, 2, b"\x02", after_gap=False)

    @pytest.mark.parametrize("index", [1.0, True, "1", None])
    def test_an_index_that_is_not_an_integer_is_a_contract_violation(self, index: object) -> None:
        with pytest.raises(StoreError):
            FrameStore().frame(index)  # type: ignore[arg-type]


class TestClear:
    def test_clear_starts_the_stream_again_at_zero(self) -> None:
        store = FrameStore(max_frames=2)
        for index in range(5):
            store.append(index, bytes([index]))
        store.clear()
        assert (store.first_index, store.count, store.total, store.dropped_frames) == (0, 0, 0, 0)
        assert store.bytes == 0 and store.latest is None
        assert store.frame(0) is None
        assert store.append(9, b"\x09") == StoredFrame(0, 9, b"\x09", after_gap=False)


class TestConstruction:
    @pytest.mark.parametrize("max_frames", [0, -1, True, 2.5, "5", None])
    def test_the_frame_limit_is_a_positive_integer(self, max_frames: object) -> None:
        with pytest.raises(StoreError, match="max_frames"):
            FrameStore(max_frames=max_frames)  # type: ignore[arg-type]

    @pytest.mark.parametrize("max_bytes", [0, 1, 65_535, True, 1.5, "65536", None])
    def test_the_byte_limit_covers_at_least_one_frame(self, max_bytes: object) -> None:
        # Otherwise there would be moments with nothing to show at all.
        with pytest.raises(StoreError, match="max_bytes"):
            FrameStore(max_bytes=max_bytes)  # type: ignore[arg-type]

    def test_a_frame_too_big_for_the_store_is_refused(self) -> None:
        store = FrameStore(max_bytes=MAX_FRAME_BYTES)
        with pytest.raises(StoreError, match="cannot fit"):
            store.append(1, b"\x01" * (MAX_FRAME_BYTES + 1))
        assert store.count == 0
