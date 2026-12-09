"""``FirmwareFileReader`` tests: real files under ``tmp_path`` only."""

from __future__ import annotations

import os

import pytest

from egt.tools.firmware.application.ports import FileReadError
from egt.tools.firmware.infrastructure.file_reader import FirmwareFileReader


class TestReads:
    def test_reads_the_whole_file(self, tmp_path) -> None:
        path = tmp_path / "fw.elf"
        path.write_bytes(b"\x7fELF" + b"\x00" * 20)
        reader = FirmwareFileReader()
        assert reader.read(str(path)) == path.read_bytes()
        assert reader.max_bytes == 64 << 20

    def test_an_empty_file_is_allowed(self, tmp_path) -> None:
        path = tmp_path / "empty.map"
        path.write_bytes(b"")
        assert FirmwareFileReader().read(str(path)) == b""

    def test_a_file_exactly_at_the_limit_is_allowed(self, tmp_path) -> None:
        path = tmp_path / "exact.bin"
        path.write_bytes(b"x" * 16)
        assert FirmwareFileReader(max_bytes=16).read(str(path)) == b"x" * 16


class TestRefusals:
    def test_a_file_over_the_limit_is_refused_before_reading(self, tmp_path) -> None:
        path = tmp_path / "big.bin"
        path.write_bytes(b"x" * 32)
        with pytest.raises(FileReadError, match="文件过大") as raised:
            FirmwareFileReader(max_bytes=16).read(str(path))
        assert str(path) in str(raised.value)
        assert "16" in str(raised.value)

    def test_a_missing_file(self, tmp_path) -> None:
        path = tmp_path / "missing.elf"
        with pytest.raises(FileReadError, match="文件不存在") as raised:
            FirmwareFileReader().read(str(path))
        assert str(path) in str(raised.value)

    def test_a_directory(self, tmp_path) -> None:
        with pytest.raises(FileReadError, match="目录") as raised:
            FirmwareFileReader().read(str(tmp_path))
        assert str(tmp_path) in str(raised.value)

    def test_a_non_regular_file(self, tmp_path) -> None:
        target = tmp_path / "target.bin"
        target.write_bytes(b"data")
        link = tmp_path / "link.bin"
        try:
            os.symlink(target, link)
        except (OSError, NotImplementedError):
            pytest.skip("symlinks are not available")
        assert FirmwareFileReader().read(str(link)) == b"data"

    def test_a_non_text_path(self) -> None:
        with pytest.raises(FileReadError, match="字符串"):
            FirmwareFileReader().read(123)  # type: ignore[arg-type]

    def test_a_path_with_an_embedded_nul(self) -> None:
        with pytest.raises(FileReadError, match="路径无效"):
            FirmwareFileReader().read("bad\x00.elf")

    def test_an_empty_path(self) -> None:
        with pytest.raises(FileReadError, match="为空"):
            FirmwareFileReader().read("   ")

    @pytest.mark.skipif(os.geteuid() == 0, reason="root ignores file permissions")
    def test_an_unreadable_file(self, tmp_path) -> None:
        path = tmp_path / "secret.elf"
        path.write_bytes(b"data")
        path.chmod(0)
        try:
            with pytest.raises(FileReadError, match="没有权限"):
                FirmwareFileReader().read(str(path))
        finally:
            path.chmod(0o600)


class TestConstruction:
    def test_the_limit_must_be_positive(self) -> None:
        with pytest.raises(ValueError, match="positive"):
            FirmwareFileReader(max_bytes=0)

    def test_the_limit_must_be_an_int(self) -> None:
        with pytest.raises(TypeError, match="int"):
            FirmwareFileReader(max_bytes=True)  # type: ignore[arg-type]
