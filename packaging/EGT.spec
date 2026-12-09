# -*- mode: python ; coding: utf-8 -*-
"""PyInstaller build for EGT (onedir; a .app bundle on macOS).

Build from the repository root:

    .venv/bin/python scripts/build_binary.py

The ``crc`` tool is discovered through the ``egt.tools`` entry point: its
metadata is copied into the bundle and its module is a hidden import, because
nothing imports it statically. Everything else is reached from
``egt.app.cli``.
"""

import re
import sys
from pathlib import Path

from PyInstaller.utils.hooks import copy_metadata

ROOT = Path(SPECPATH).parent
sys.path.insert(0, str(ROOT / "packaging"))
from plugin_discovery import installed_plugin_targets  # noqa: E402

VERSION = re.search(
    r'__version__ = "([^"]+)"', (ROOT / "src" / "egt" / "__init__.py").read_text()
).group(1)

# Every egt.tools entry point installed at build time: metadata (the entry
# point table) and module (hidden import - nothing imports the plugin
# statically). On a frozen app, runtime plugin installation is not possible;
# this is the whole plugin story for the bundle.
datas = []
hiddenimports = []
copied = set()
for target in installed_plugin_targets():
    if target.distribution not in copied:
        datas += copy_metadata(target.distribution)
        copied.add(target.distribution)
    hiddenimports.append(target.module)

a = Analysis(
    [str(ROOT / "packaging" / "egt_entry.py")],
    pathex=[str(ROOT / "src")],
    binaries=[],
    datas=datas,
    hiddenimports=hiddenimports,
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=[],
    noarchive=False,
)
pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    [],
    exclude_binaries=True,
    name="EGT",
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=False,
    console=False,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
)
coll = COLLECT(
    exe,
    a.binaries,
    a.datas,
    strip=False,
    upx=False,
    upx_exclude=[],
    name="EGT",
)

if sys.platform == "darwin":
    app = BUNDLE(
        coll,
        name="EGT.app",
        icon=None,
        bundle_identifier="org.egt.toolbench",
        info_plist={
            "CFBundleDisplayName": "EGT",
            "CFBundleShortVersionString": VERSION,
            "CFBundleVersion": VERSION,
            "NSHighResolutionCapable": True,
            "LSMinimumSystemVersion": "12.0",
            "NSRequiresAquaSystemAppearance": False,
        },
    )
