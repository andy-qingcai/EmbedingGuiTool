"""``FileSource`` against real files inside pytest's ``tmp_path`` (and nowhere else)."""

from __future__ import annotations

from pathlib import Path

import pytest

from egt.tools.hci.application import messages
from egt.tools.hci.application.ports import HciFileError
from egt.tools.hci.infrastructure.file_source import FileSource

DATA = b"btsnoop\0" + b"\x00" * 8 + b"\x01\x02\x03"


@pytest.fixture()
def source() -> FileSource:
    return FileSource()


class TestSize:
    def test_the_size_of_a_normal_file(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "btsnoop_hci.log"
        path.write_bytes(DATA)
        assert source.size(path) == len(DATA)

    def test_an_empty_file_is_zero_bytes(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "empty.log"
        path.write_bytes(b"")
        assert source.size(path) == 0

    def test_a_missing_path_names_the_file(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "missing.log"
        with pytest.raises(HciFileError) as raised:
            source.size(path)
        assert str(raised.value) == messages.file_not_found(str(path))
        assert isinstance(raised.value.__cause__, FileNotFoundError)

    def test_a_directory_is_not_a_file(self, tmp_path: Path, source: FileSource) -> None:
        directory = tmp_path / "a-directory"
        directory.mkdir()
        with pytest.raises(HciFileError) as raised:
            source.size(directory)
        assert str(raised.value) == messages.not_a_file(str(directory))

    def test_a_path_with_a_nul_byte_is_unreadable(self, source: FileSource) -> None:
        with pytest.raises(HciFileError) as raised:
            source.size(Path("bad\x00.log"))
        assert "无法读取" in str(raised.value)

    def test_a_path_under_a_regular_file_reads_as_missing(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        file_path = tmp_path / "plain.log"
        file_path.write_bytes(b"x")
        below = file_path / "child.log"
        with pytest.raises(HciFileError) as raised:
            source.size(below)
        assert str(raised.value) == messages.file_not_found(str(below))


class TestRead:
    def test_the_whole_file_is_returned(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "btsnoop_hci.log"
        path.write_bytes(DATA)
        assert source.read(path, max_bytes=1024) == DATA

    def test_an_empty_file_reads_as_no_bytes(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "empty.log"
        path.write_bytes(b"")
        assert source.read(path, max_bytes=1024) == b""

    def test_a_file_over_the_limit_is_refused_before_reading(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        path = tmp_path / "big.log"
        path.write_bytes(DATA)
        with pytest.raises(HciFileError) as raised:
            source.read(path, max_bytes=len(DATA) - 1)
        assert "太大" in str(raised.value)
        assert str(len(DATA)) in str(raised.value)

    def test_a_missing_file_is_reported(self, tmp_path: Path, source: FileSource) -> None:
        path = tmp_path / "missing.log"
        with pytest.raises(HciFileError) as raised:
            source.read(path, max_bytes=1024)
        assert str(raised.value) == messages.file_not_found(str(path))

    def test_a_limit_of_zero_still_allows_an_empty_file(
        self, tmp_path: Path, source: FileSource
    ) -> None:
        path = tmp_path / "empty.log"
        path.write_bytes(b"")
        assert source.read(path, max_bytes=0) == b""
