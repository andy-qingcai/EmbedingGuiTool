"""Queued Qt bridge from the firmware worker thread to the GUI thread.

The only job of this object is to accept a snapshot on the worker thread and
emit it as a Qt signal: a signal emitted from a foreign thread is delivered
through the receiver's event loop, so the pane's ``apply_snapshot`` runs on the
GUI thread even though the service called the bridge on its worker.
"""

from __future__ import annotations

import logging

from PyQt6.QtCore import QObject, pyqtSignal

from egt.tools.firmware.application.dtos import FirmwareSnapshot

_LOG = logging.getLogger(__name__)


class FirmwareBridge(QObject):
    """Receives :class:`FirmwareSnapshot` objects from the worker and re-emits them."""

    snapshot_ready = pyqtSignal(object)

    def on_snapshot(self, snapshot: FirmwareSnapshot) -> None:
        try:
            self.snapshot_ready.emit(snapshot)
        except Exception:  # noqa: BLE001 - a Qt object may already be gone at shutdown
            _LOG.exception("firmware bridge: emitting a snapshot failed")

    def stop(self) -> None:
        """Drop pending deliveries before the bridge is deleted (idempotent)."""
        try:
            self.snapshot_ready.disconnect()
        except (TypeError, RuntimeError):
            # Nothing connected (never started, or already stopped): not a failure.
            pass
