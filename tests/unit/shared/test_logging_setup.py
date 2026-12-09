"""Logging setup: stderr plus a rotating file that never blocks startup."""

from __future__ import annotations

import logging
from pathlib import Path

import pytest

from egt.shared.logging_setup import default_log_file, setup_logging
from egt.shared.paths import user_data_dir


@pytest.fixture(autouse=True)
def _restore_root_logging():
    root = logging.getLogger()
    handlers, level = list(root.handlers), root.level
    yield
    for handler in list(root.handlers):
        root.removeHandler(handler)
        handler.close()
    for handler in handlers:
        root.addHandler(handler)
    root.setLevel(level)


def flush_all() -> None:
    for handler in logging.getLogger().handlers:
        handler.flush()


def test_a_record_lands_in_the_file_and_on_stderr(tmp_path: Path, capsys) -> None:  # noqa: ANN001
    log_file = tmp_path / "nested" / "egt.log"
    setup_logging(logging.INFO, log_file=log_file)
    logging.getLogger("egt.test").info("hello file")
    flush_all()
    assert "hello file" in log_file.read_text(encoding="utf-8")
    assert "hello file" in capsys.readouterr().err


def test_the_file_rotates_when_it_grows(tmp_path: Path) -> None:
    log_file = tmp_path / "egt.log"
    setup_logging(logging.INFO, log_file=log_file, max_bytes=300, backup_count=1)
    logger = logging.getLogger("egt.rotate")
    for number in range(50):
        logger.info("record %02d %s", number, "x" * 50)
    flush_all()
    assert log_file.exists() and log_file.with_suffix(".log.1").exists()


def test_an_unwritable_log_path_does_not_keep_the_app_from_starting(
    tmp_path: Path, capsys
) -> None:  # noqa: ANN001
    blocker = tmp_path / "blocker"
    blocker.write_text("not a directory", encoding="utf-8")
    setup_logging(logging.INFO, log_file=blocker / "egt.log")
    assert logging.getLogger().handlers  # stderr is still there
    assert "无法写日志文件" in capsys.readouterr().err


def test_the_default_path_honours_the_environment(tmp_path: Path) -> None:
    assert default_log_file({"EGT_LOG_DIR": str(tmp_path)}) == tmp_path / "egt.log"
    assert default_log_file({}) == user_data_dir() / "logs" / "egt.log"
