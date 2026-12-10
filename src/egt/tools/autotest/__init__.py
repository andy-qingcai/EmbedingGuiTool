"""Production-test automation: scripted serial commands with recorded verdicts.

Four layers, dependencies inward only::

    domain          pure Python: plan validation, response matching, result records
    application     the run state machine, its worker thread and the facade
    infrastructure  the serial-tool adapter and the on-disk report writer
    presentation    PyQt6 pane, bridge and plugin module

The tool owns no port: it sends and listens through the serial tool's facade.
A run always writes a report directory under ``<workspace>/sessions/``.
"""

from __future__ import annotations
