"""The tool-local composition helper builds a usable service over the real reader."""

from __future__ import annotations

import time

from egt.tools.firmware.application.facade import FirmwareApi
from egt.tools.firmware.composition import create_default_api
from tests.unit.firmware.elf_fixture import build_elf


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001 - test helper
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


def test_create_default_api_wires_the_production_reader() -> None:
    api = create_default_api()
    try:
        assert isinstance(api, FirmwareApi)
        assert api.snapshot().loading is False
        assert api.snapshot().elf is None
    finally:
        api.shutdown(2.0)


def test_the_default_stack_reads_a_real_file(tmp_path) -> None:
    path = tmp_path / "fw.elf"
    path.write_bytes(build_elf())
    api = create_default_api()
    try:
        api.load_elf(str(path))
        wait_until(
            lambda: not api.snapshot().loading and api.snapshot().elf is not None
        )
        snapshot = api.snapshot()
        assert snapshot.error is None
        assert snapshot.source_path == str(path)
        assert snapshot.elf is not None
        assert snapshot.elf.symbols
    finally:
        api.shutdown(2.0)


def test_the_default_stack_refuses_a_file_over_its_limit(tmp_path) -> None:
    path = tmp_path / "big.elf"
    path.write_bytes(b"x" * 32)
    api = create_default_api(max_file_bytes=16)
    try:
        api.load_elf(str(path))
        wait_until(lambda: not api.snapshot().loading)
        snapshot = api.snapshot()
        assert snapshot.error is not None
        assert "文件过大" in snapshot.error
        assert snapshot.elf is None
    finally:
        api.shutdown(2.0)
