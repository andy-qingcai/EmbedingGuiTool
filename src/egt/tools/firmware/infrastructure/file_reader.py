"""Bounded file reader for ELF and map files.

The adapter reads the whole file because both parsers need random access to
their bytes. It refuses anything larger than ``max_bytes`` (64 MiB by
default) before reading, and turns the usual path failures into Chinese
messages that name the path: the pane shows them verbatim.
"""

from __future__ import annotations

import stat as stat_module
from pathlib import Path

from egt.tools.firmware.application.ports import MAX_FILE_BYTES, FileReadError


class FirmwareFileReader:
    """A :class:`~egt.tools.firmware.application.ports.FileReaderPort` over the local disk."""

    def __init__(self, max_bytes: int = MAX_FILE_BYTES) -> None:
        if isinstance(max_bytes, bool) or not isinstance(max_bytes, int):
            raise TypeError("max_bytes must be an int")
        if max_bytes <= 0:
            raise ValueError("max_bytes must be positive")
        self._max_bytes = max_bytes

    @property
    def max_bytes(self) -> int:
        return self._max_bytes

    def read(self, path: str) -> bytes:
        if not isinstance(path, str):
            raise FileReadError(f"文件路径必须是字符串，收到 {type(path).__name__}")
        if not path.strip():
            raise FileReadError("文件路径为空")
        target = Path(path)
        try:
            info = target.stat()
        except FileNotFoundError:
            raise FileReadError(f"文件不存在：{path}") from None
        except IsADirectoryError:
            raise FileReadError(f"这是一个目录，不是文件：{path}") from None
        except PermissionError:
            raise FileReadError(f"没有权限读取：{path}") from None
        except ValueError:
            # An embedded NUL byte makes the path invalid before the OS sees it.
            raise FileReadError(f"路径无效，无法读取：{path!r}") from None
        except OSError as exc:
            raise FileReadError(f"无法访问文件 {path}：{exc.strerror or exc}") from None

        if stat_module.S_ISDIR(info.st_mode):
            raise FileReadError(f"这是一个目录，不是文件：{path}")
        if not stat_module.S_ISREG(info.st_mode):
            raise FileReadError(f"不是普通文件：{path}")
        if info.st_size > self._max_bytes:
            raise FileReadError(
                f"文件过大：{path}（{info.st_size} 字节，上限 {self._max_bytes} 字节）"
            )
        try:
            data = target.read_bytes()
        except FileNotFoundError:
            raise FileReadError(f"文件不存在：{path}") from None
        except IsADirectoryError:
            raise FileReadError(f"这是一个目录，不是文件：{path}") from None
        except PermissionError:
            raise FileReadError(f"没有权限读取：{path}") from None
        except OSError as exc:
            raise FileReadError(f"无法读取文件 {path}：{exc.strerror or exc}") from None
        if len(data) > self._max_bytes:
            # The file grew between stat() and read(); the limit still holds.
            raise FileReadError(
                f"文件过大：{path}（{len(data)} 字节，上限 {self._max_bytes} 字节）"
            )
        return data
