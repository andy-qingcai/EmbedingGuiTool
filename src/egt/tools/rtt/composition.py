"""Tool-root composition for a no-argument ``RttToolModule``.

A tool that needs infrastructure is normally built by the workbench's
composition root (``egt.app.bootstrap``). The RTT tool has no row there yet -
this change is scoped to its own package - so the module builds its production
service here: application service + GDB session adapter. A tool-root module is
not one of the four layers, which is why it may wire both (the same shape as
``egt.plugins.crc.module``, an entry-point shim at the context root).

No probe is touched by importing or building this: a socket is opened only when
the user presses 「连接」.
"""

from __future__ import annotations

from egt.tools.rtt.application.facade import RttApi
from egt.tools.rtt.application.service import RttService
from egt.tools.rtt.infrastructure.gdb_session import GdbRttSessionFactory


def build_default_api() -> RttApi:
    """The production object graph of the RTT tool (one service, one GDB factory)."""
    return RttService(GdbRttSessionFactory())


__all__ = ["build_default_api"]
