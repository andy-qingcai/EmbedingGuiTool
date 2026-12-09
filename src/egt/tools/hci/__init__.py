"""HCI-log bounded context: Android btsnoop logs, decoded for Bluetooth debugging.

The tool reads a ``btsnoop`` file (the ``btsnoop_hci.log`` of an Android bug
report), splits it into HCI packets and describes what each one is. Same four
layers and the same ingest -> process -> display rule as the other tools::

    domain          pure Python: the btsnoop reader and the HCI packet decoder
    application     use cases (HciApi), the filter, ports, worker runtime
    infrastructure  the file reader (path and size errors)
    presentation    Qt table, filter bar and detail view (the display stage)

The file never reaches the display: the worker parses it, and the pane asks
the facade for the rows of the current filter. The tool touches no hardware.
"""

from __future__ import annotations

from egt.tools.hci.application.service import DEFAULT_MAX_FILE_BYTES, DEFAULT_MAX_ROWS, HciService
from egt.tools.hci.infrastructure.file_source import FileSource

__all__ = ["DEFAULT_MAX_FILE_BYTES", "DEFAULT_MAX_ROWS", "HciService", "create_service"]


def create_service(
    *,
    max_file_bytes: int = DEFAULT_MAX_FILE_BYTES,
    max_rows: int = DEFAULT_MAX_ROWS,
) -> HciService:
    """The production service: the application layer wired to the file reader.

    The tool's presentation layer uses this factory because it must not import
    infrastructure itself (``tests/architecture/test_layering.py``); the
    composition root may inject another file port instead.
    """
    return HciService(
        file_port=FileSource(),
        max_file_bytes=max_file_bytes,
        max_rows=max_rows,
    )
