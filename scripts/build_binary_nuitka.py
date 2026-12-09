"""Build the frozen EGT application with Nuitka (the A/B alternative).

    .venv/bin/pip install -e ".[packaging-nuitka]"
    .venv/bin/python scripts/build_binary_nuitka.py

Nuitka compiles the Python sources to C first, then links them: a real
standalone binary instead of a bundled interpreter. The build is much slower
(minutes) and needs a C compiler; the output lands under ``dist-nuitka/``.

Every installed ``egt.tools`` entry point is collected the same way the
PyInstaller spec does it: its distribution metadata (the entry-point table)
and its module. A frozen app cannot install plugins at runtime.
"""

from __future__ import annotations

import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist-nuitka"
ENTRY = ROOT / "packaging" / "egt_entry.py"

sys.path.insert(0, str(ROOT / "packaging"))
from plugin_discovery import installed_plugin_targets  # noqa: E402


def version() -> str:
    text = (ROOT / "src" / "egt" / "__init__.py").read_text(encoding="utf-8")
    return re.search(r'__version__ = "([^"]+)"', text).group(1)


def size(path: Path) -> str:
    if path.is_file():
        return f"{path.stat().st_size / 1e6:.1f} MB"
    seen: set[tuple[int, int]] = set()
    total = 0
    for item in path.rglob("*"):
        if item.is_symlink() or not item.is_file():
            continue
        stat = item.stat()
        key = (stat.st_dev, stat.st_ino)
        if key in seen:
            continue
        seen.add(key)
        total += stat.st_size
    return f"{total / 1e6:.1f} MB"


def main() -> int:
    try:
        import nuitka  # noqa: F401 - only the presence is checked
    except ImportError:
        print(
            'Nuitka is not installed: .venv/bin/pip install -e ".[packaging-nuitka]"',
            file=sys.stderr,
        )
        return 2

    if DIST.is_dir():
        shutil.rmtree(DIST)
    DIST.mkdir(parents=True)

    command = [
        sys.executable,
        "-m",
        "nuitka",
        "--standalone",
        "--assume-yes-for-downloads",
        f"--output-dir={DIST}",
        "--output-filename=EGT",
        "--enable-plugins=pyqt6",
        "--include-package=egt",
        "--include-distribution-metadata=egt",
    ]
    if sys.platform == "darwin":
        command += [
            "--macos-create-app-bundle",
            "--macos-app-name=EGT",
            f"--macos-app-version={version()}",
        ]
    for target in installed_plugin_targets():
        if target.distribution != "egt":
            command.append(f"--include-distribution-metadata={target.distribution}")
        if not target.module.startswith("egt."):
            command.append(f"--include-module={target.module}")
    command.append(str(ENTRY))

    print("building:", " ".join(command))
    completed = subprocess.run(command, cwd=ROOT, check=False)
    if completed.returncode != 0:
        print(f"Nuitka failed (exit {completed.returncode})", file=sys.stderr)
        return completed.returncode

    artifacts = sorted([*DIST.glob("*.app"), *DIST.glob("*.dist"), *DIST.glob("EGT*")])
    if not artifacts:
        print("Nuitka reported success but produced no artifact", file=sys.stderr)
        return 1
    for artifact in artifacts:
        if artifact.is_dir():
            print(f"artifact: {artifact.relative_to(ROOT)}  ({size(artifact)})")
        else:
            print(f"artifact: {artifact.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
