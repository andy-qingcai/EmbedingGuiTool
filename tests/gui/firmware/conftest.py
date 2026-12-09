"""Firmware GUI tests: take activated modules down before anything is painted.

A module keeps its pane, bridge and api in a cycle; collecting that cycle while
a widget is painting crashes the process. Tests that activate a module
register it here and it is deactivated before the next paint (same policy as
``tests/gui/heatmap/conftest.py``).
"""

from __future__ import annotations

import gc
from collections.abc import Iterator

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent

_MODULES: list[object] = []


def keep(module: object) -> None:
    _MODULES.append(module)


@pytest.fixture(autouse=True)
def _take_down_what_the_test_left(qapp) -> Iterator[None]:
    yield
    gc.collect()
    while _MODULES:
        module = _MODULES.pop()
        deactivate = getattr(module, "deactivate", None)
        if deactivate is not None:
            deactivate()
    app = QCoreApplication.instance()
    if app is not None:
        QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)
    gc.collect()
