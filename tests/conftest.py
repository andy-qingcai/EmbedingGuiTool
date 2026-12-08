"""Suite-wide test configuration.

Every test runs offline. Qt tests use the ``offscreen`` platform so they work
on headless CI machines and never open windows on the developer's desktop.
"""

from __future__ import annotations

import os

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
