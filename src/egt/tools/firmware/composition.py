"""Tool-local composition helper for the firmware analysis tool.

The workbench composition root is deliberately not edited by this change, and
``ToolModule`` instances must be constructible without arguments (entry points
do that). This module is the small object graph the tool builds for itself:
the worker service over the bounded file reader.

It sits at the package root and not in a layer: it is the one place in this
context that is allowed to know both the application service and its
infrastructure adapter. The display imports only this factory and the facade.
"""

from __future__ import annotations

from egt.tools.firmware.application.facade import FirmwareApi
from egt.tools.firmware.application.ports import MAX_FILE_BYTES
from egt.tools.firmware.application.service import FirmwareService
from egt.tools.firmware.infrastructure.file_reader import FirmwareFileReader

__all__ = ["create_default_api"]


def create_default_api(*, max_file_bytes: int = MAX_FILE_BYTES) -> FirmwareApi:
    """A service wired to the production file reader (no port is ever opened)."""
    return FirmwareService(FirmwareFileReader(max_bytes=max_file_bytes))
