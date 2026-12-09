"""``FileSource`` against real files inside pytest's ``tmp_path`` (and nowhere else).

Every test works on real bytes on disk; no port is touched and nothing
outside the temp directory is read or written. The handle-closing tests patch
``builtins.open`` with a recording wrapper that delegates unchanged, so the
adapter's actual file handles can be inspected.
"""

from __future__ import annotations

import builtins
from pathlib import Path
from typing import BinaryIO

import pytest

from egt.tools.heatmap.application import messages
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.infrastructure.file_source import BLOCK_BYTES, FileSource

PATTERN = bytes(range(256))


def content(*, blocks: int = 0, remainder: int = 0) -> bytes:
    """Deterministic content of ``blocks`` full blocks plus ``remainder`` bytes."""
    total = blocks * BLOCK_BYTES + remainder
    return (PATTERN * (total // len(PATTERN) + 1))[:total]


@pytest.fixture()
def source() -> FileSource:
    return FileSource()


class TestSize:
    def test_a_path_with_an_embedded_nul_is_unreadable(self, source: FileSource) -> None:
        with pytest.raises(SourceError) as raised:
            source.size(Path("bad\x00.bin"))
        assert "无法读取文件" in str(raised.value)

    def test_the_size_of_a_normal_file(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "frames.bin"
        path.write_bytes(content(blocks=1, remainder=17))
        assert source.size(path) == BLOCK_BYTES + 17

    def test_an_empty_file_is_zero_bytes(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "empty.bin"
        path.write_bytes(b"")
        assert source.size(path) == 0

    def test_a_missing_path_names_the_file(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "missing.bin"
        with pytest.raises(SourceError) as raised:
            source.size(path)
        assert str(raised.value) == messages.file_not_found(str(path))
        assert isinstance(raised.value.__cause__, FileNotFoundError)

    def test_a_directory_is_not_a_file(self, tmp_path: Path, source: FileSource) -> None:
        directory = tmp_path / "a-directory"
        directory.mkdir()
        with pytest.raises(SourceError) as raised:
            source.size(directory)
        assert str(raised.value) == messages.not_a_file(str(directory))

    def test_a_path_under_a_regular_file_reads_as_missing(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        file_path = tmp_path / "plain.bin"
        file_path.write_bytes(b"x")
        below = file_path / "child.bin"  # a "directory" that is really a file
        with pytest.raises(SourceError) as raised:
            source.size(below)
        assert str(raised.value) == messages.file_not_found(str(below))
        assert isinstance(raised.value.__cause__, NotADirectoryError)


class TestChunksExactBytes:
    def test_an_empty_file_yields_nothing(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "empty.bin"
        path.write_bytes(b"")
        assert list(source.chunks(path, max_bytes=BLOCK_BYTES)) == []

    def test_a_file_smaller_than_one_block(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "small.bin"
        expected = content(remainder=100)
        path.write_bytes(expected)
        chunks = list(source.chunks(path, max_bytes=BLOCK_BYTES))
        assert chunks == [expected]

    def test_exactly_one_block(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "one.bin"
        expected = content(blocks=1)
        path.write_bytes(expected)
        chunks = list(source.chunks(path, max_bytes=BLOCK_BYTES))
        assert chunks == [expected]

    def test_several_blocks_plus_remainder(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "big.bin"
        expected = content(blocks=3, remainder=10)
        path.write_bytes(expected)
        chunks = list(source.chunks(path, max_bytes=len(expected)))
        assert [len(chunk) for chunk in chunks] == [BLOCK_BYTES, BLOCK_BYTES, BLOCK_BYTES, 10]
        assert all(len(chunk) <= BLOCK_BYTES for chunk in chunks)
        assert b"".join(chunks) == expected


class TestMaxBytes:
    def test_a_limit_equal_to_the_size_passes(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "one.bin"
        expected = content(blocks=1)
        path.write_bytes(expected)
        assert list(source.chunks(path, max_bytes=BLOCK_BYTES)) == [expected]

    def test_one_byte_less_stops_with_an_error_and_yields_nothing_beyond(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        path = tmp_path / "one.bin"
        path.write_bytes(content(blocks=1))
        iterator = source.chunks(path, max_bytes=BLOCK_BYTES - 1)
        with pytest.raises(SourceError) as raised:
            next(iterator)
        expected = messages.file_too_large(str(path), BLOCK_BYTES, BLOCK_BYTES - 1)
        assert str(raised.value) == expected
        assert list(iterator) == []  # the limit stops the stream for good

    def test_blocks_that_fit_are_yielded_before_the_cut(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        path = tmp_path / "big.bin"
        path.write_bytes(content(blocks=2, remainder=5))
        iterator = source.chunks(path, max_bytes=BLOCK_BYTES + 3)
        first = next(iterator)
        assert len(first) == BLOCK_BYTES  # fits entirely under the limit
        with pytest.raises(SourceError):
            next(iterator)  # the second block would overshoot: nothing yielded

    def test_the_error_names_file_and_limit_for_a_small_file(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        path = tmp_path / "small.bin"
        path.write_bytes(content(remainder=100))
        with pytest.raises(SourceError) as raised:
            list(source.chunks(path, max_bytes=99))
        assert str(raised.value) == messages.file_too_large(str(path), 100, 99)


class TestErrorsBeforeTheFirstBlock:
    def test_a_missing_path(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "missing.bin"
        with pytest.raises(SourceError) as raised:
            list(source.chunks(path, max_bytes=1000))
        assert str(raised.value) == messages.file_not_found(str(path))

    def test_a_directory(self, tmp_path: Path, source: FileSource) -> None:
        directory = tmp_path / "a-directory"
        directory.mkdir()
        with pytest.raises(SourceError) as raised:
            list(source.chunks(directory, max_bytes=1000))
        assert str(raised.value) == messages.not_a_file(str(directory))

    def test_a_path_under_a_regular_file(self, tmp_path: Path, source: FileSource) -> None:
        file_path = tmp_path / "plain.bin"
        file_path.write_bytes(b"x")
        with pytest.raises(SourceError) as raised:
            list(source.chunks(file_path / "child.bin", max_bytes=1000))
        assert str(raised.value) == messages.file_not_found(str(file_path / "child.bin"))


def track_opens(monkeypatch: pytest.MonkeyPatch) -> list[BinaryIO]:
    """Route ``open`` through the real one, recording every binary-mode handle."""
    opened: list[BinaryIO] = []
    real_open = builtins.open

    def tracking_open(file: object, mode: str = "r", *args: object, **kwargs: object) -> object:
        handle = real_open(file, mode, *args, **kwargs)  # type: ignore[arg-type]
        if "b" in mode:
            opened.append(handle)  # type: ignore[arg-type]
        return handle

    monkeypatch.setattr(builtins, "open", tracking_open)
    return opened


class TestHandleClosing:
    def test_abandoning_after_one_block_closes_the_file(
        self, tmp_path: Path, source: FileSource, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        path = tmp_path / "big.bin"
        path.write_bytes(content(blocks=2))
        opened = track_opens(monkeypatch)
        iterator = source.chunks(path, max_bytes=10**9)
        assert len(next(iterator)) == BLOCK_BYTES
        iterator.close()  # the caller walks away mid-read
        assert len(opened) == 1 and opened[0].closed

    def test_the_too_large_exit_closes_the_file(
        self, tmp_path: Path, source: FileSource, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        path = tmp_path / "one.bin"
        path.write_bytes(content(blocks=1))
        opened = track_opens(monkeypatch)
        iterator = source.chunks(path, max_bytes=BLOCK_BYTES - 1)
        with pytest.raises(SourceError):
            next(iterator)
        assert len(opened) == 1 and opened[0].closed

    def test_reading_to_exhaustion_closes_the_file(
        self, tmp_path: Path, source: FileSource, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        path = tmp_path / "small.bin"
        path.write_bytes(content(remainder=3))
        opened = track_opens(monkeypatch)
        assert list(source.chunks(path, max_bytes=1000)) == [content(remainder=3)]
        assert len(opened) == 1 and opened[0].closed
