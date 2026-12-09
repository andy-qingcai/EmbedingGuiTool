"""Reading a log file from disk, with path and size errors as sentences.

The adapter is the only place the HCI-log context touches the file system. It
maps the standard exceptions to :class:`~egt.tools.hci.application.ports.HciFileError`
so the application layer never sees ``FileNotFoundError`` or ``OSError``.
"""

from __future__ import annotations

import stat
from pathlib import Path

from egt.tools.hci.application import messages
from egt.tools.hci.application.ports import HciFileError


class FileSource:
    """A read-only local file: its size, and its bytes up to a limit."""

    def size(self, path: Path) -> int:
        try:
            info = path.stat()
        except FileNotFoundError as exc:
            raise HciFileError(messages.file_not_found(str(path))) from exc
        except NotADirectoryError as exc:
            raise HciFileError(messages.file_not_found(str(path))) from exc
        except (OSError, ValueError) as exc:  # ValueError: a path with a NUL byte
            raise HciFileError(messages.file_unreadable(str(path))) from exc
        if not stat.S_ISREG(info.st_mode):
            raise HciFileError(messages.not_a_file(str(path)))
        return info.st_size

    def read(self, path: Path, *, max_bytes: int) -> bytes:
        """The whole file; a file larger than ``max_bytes`` is refused unread."""
        limit = max(int(max_bytes), 1)
        size = self.size(path)  # before reading: a too large file is not read at all
        if size > limit:
            raise HciFileError(messages.file_too_large(str(path), size, limit))
        try:
            with path.open("rb") as handle:
                data = handle.read(limit + 1)
        except FileNotFoundError as exc:
            raise HciFileError(messages.file_not_found(str(path))) from exc
        except NotADirectoryError as exc:
            raise HciFileError(messages.file_not_found(str(path))) from exc
        except (OSError, ValueError) as exc:
            raise HciFileError(messages.file_unreadable(str(path))) from exc
        if len(data) > limit:  # it grew between the stat and the read
            raise HciFileError(messages.file_too_large(str(path), len(data), limit))
        return data
