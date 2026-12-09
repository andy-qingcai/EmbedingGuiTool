"""HCI-log GUI tests: what a test leaves behind is taken down at a safe point.

A tool module keeps its pane, its bridge and (through the bridge) itself in a
reference cycle with the api it was given. A collection may run inside a
widget's paintEvent; the module is therefore deactivated before the test ends,
and leftover cycles are collected while no paint is running (the same rule as
the heatmap's tests).
"""

from __future__ import annotations

import gc
from collections.abc import Iterator

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent

_MODULES: list[object] = []


def keep(module: object) -> None:
    """Have ``module.deactivate()`` run when the test ends (whatever the test does itself)."""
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
