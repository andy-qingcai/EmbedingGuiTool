"""Logging configuration (shared kernel): stderr and a rotating file.

The terminal handler serves development; the file handler exists so a GUI
launch (``EGT.app`` from Finder, a desktop shortcut) still leaves a log the
next morning. The default location is the per-user data directory; tests and
CI point ``EGT_LOG_DIR`` at a temporary directory.

``setup_logging`` never raises for an unwritable log path: a run without a log
file is worse than one with, but not bad enough to keep the application from
starting.
"""

from __future__ import annotations

import logging
import os
import sys
from collections.abc import Mapping
from logging.handlers import RotatingFileHandler
from pathlib import Path
from typing import IO

from egt.shared.paths import user_data_dir

LOG_FORMAT = "%(asctime)s %(levelname)-7s %(name)s: %(message)s"
ENV_LOG_DIR = "EGT_LOG_DIR"
LOG_FILE_NAME = "egt.log"
LOG_MAX_BYTES = 5_000_000
LOG_BACKUP_COUNT = 3


def default_log_file(environ: Mapping[str, str] | None = None) -> Path:
    """``EGT_LOG_DIR/egt.log`` when set, else ``<user data>/logs/egt.log``."""
    source = os.environ if environ is None else environ
    raw = source.get(ENV_LOG_DIR, "").strip()
    base = Path(raw).expanduser() if raw else user_data_dir() / "logs"
    return base / LOG_FILE_NAME


def setup_logging(
    level: int = logging.INFO,
    *,
    stream: IO[str] | None = None,
    log_file: Path | None = None,
    max_bytes: int = LOG_MAX_BYTES,
    backup_count: int = LOG_BACKUP_COUNT,
) -> None:
    """Replace the root handlers with stderr and, when asked, a rotating file."""
    formatter = logging.Formatter(LOG_FORMAT, datefmt="%H:%M:%S")
    handlers: list[logging.Handler] = [logging.StreamHandler(stream)]
    if log_file is not None:
        try:
            log_file = Path(log_file)
            log_file.parent.mkdir(parents=True, exist_ok=True)
            handlers.append(
                RotatingFileHandler(
                    log_file,
                    maxBytes=max_bytes,
                    backupCount=backup_count,
                    encoding="utf-8",
                )
            )
        except OSError as exc:
            # The application must start even when the log directory cannot be
            # created; the console still explains why there will be no file.
            print(f"EGT: 无法写日志文件 {log_file}：{exc}", file=stream or sys.stderr)
    for handler in handlers:
        handler.setFormatter(formatter)
    root = logging.getLogger()
    for old in list(root.handlers):
        root.removeHandler(old)
        old.close()
    for handler in handlers:
        root.addHandler(handler)
    root.setLevel(level)
