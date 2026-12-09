"""File ingestion adapter: a file as a byte stream, read in bounded blocks.

:class:`FileSource` is the INGESTION side of the load/process/display split:
it moves bytes from disk and knows nothing about their content - no frame
searching, no decoding (the application layer decodes). Reading in blocks
keeps the caller responsive on large files.
"""

from __future__ import annotations

from collections.abc import Iterator
from pathlib import Path
from stat import S_ISDIR
from typing import Final

from egt.tools.heatmap.application.messages import (
    file_not_found,
    file_too_large,
    file_unreadable,
    not_a_file,
)
from egt.tools.heatmap.application.ports import SourceError

#: Upper bound of one yielded block (64 KiB): a chunk small enough that the
#: caller stays responsive, large enough that per-chunk overhead stays low.
BLOCK_BYTES: Final[int] = 65536


class FileSource:
    """``FileSourcePort`` over plain files on disk."""

    def size(self, path: Path) -> int:
        """Byte size of ``path``, with the port's error mapping."""
        name = str(path)
        try:
            info = Path(path).stat()
        except ValueError as exc:  # embedded NUL and the like: a bad path, not a bug
            raise SourceError(file_unreadable(name, str(exc))) from exc
        except (FileNotFoundError, NotADirectoryError) as exc:
            raise SourceError(file_not_found(name)) from exc
        except OSError as exc:
            raise SourceError(file_unreadable(name, str(exc))) from exc
        if S_ISDIR(info.st_mode):
            raise SourceError(not_a_file(name))
        return info.st_size

    def chunks(self, path: Path, *, max_bytes: int) -> Iterator[bytes]:
        """Yield the file's bytes in blocks of at most :data:`BLOCK_BYTES`.

        Errors are raised before the first block (a generator body only runs
        once iteration starts). Once the total read would exceed ``max_bytes``
        the error names the file and the limit and nothing beyond the limit is
        ever yielded. The file handle closes on every exit - normal
        exhaustion, the too-large exit, and abandonment by the caller.
        """
        path = Path(path)
        name = str(path)
        self.size(path)  # the same error mapping, before anything is opened
        total = 0
        try:
            stream = open(path, "rb")
        except ValueError as exc:  # a path the OS refuses to even try
            raise SourceError(file_unreadable(name, str(exc))) from exc
        except (FileNotFoundError, NotADirectoryError) as exc:
            raise SourceError(file_not_found(name)) from exc
        except OSError as exc:
            raise SourceError(file_unreadable(name, str(exc))) from exc
        with stream:
            while True:
                try:
                    block = stream.read(BLOCK_BYTES)
                except OSError as exc:
                    raise SourceError(file_unreadable(name, str(exc))) from exc
                if not block:
                    return
                if total + len(block) > max_bytes:
                    raise SourceError(file_too_large(name, total + len(block), max_bytes))
                total += len(block)
                yield block
