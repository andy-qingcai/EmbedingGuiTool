"""Build the frozen EGT application with PyInstaller.

    .venv/bin/python scripts/build_binary.py

Produces (from the repository root):

* macOS: ``dist/EGT.app`` and the same tree in ``dist/EGT/``
* Windows / Linux: ``dist/EGT/``

It builds only what this interpreter can run (an arm64 Python builds an arm64
app); code signing and notarisation are not part of this script. The packaging
tool is an optional dependency: ``pip install -e ".[packaging]"``.
"""

from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"
BUILD = ROOT / "build" / "pyinstaller"
SPEC = ROOT / "packaging" / "EGT.spec"

sys.path.insert(0, str(ROOT / "packaging"))
from plugin_discovery import installed_plugin_targets  # noqa: E402


def _size(path: Path) -> str:
    """Disk size of an artifact, counting every real file once (symlinks skipped)."""
    if path.is_file():
        return f"{path.stat().st_size / 1e6:.1f} MB"
    seen: set[tuple[int, int]] = set()
    total = 0
    for item in path.rglob("*"):
        if item.is_symlink() or not item.is_file():
            continue
        stat = item.stat()
        key = (stat.st_dev, stat.st_ino)
        if key in seen:  # a hard link to a file already counted
            continue
        seen.add(key)
        total += stat.st_size
    return f"{total / 1e6:.1f} MB"


def main() -> int:
    try:
        import PyInstaller  # noqa: F401 - only the presence is checked
    except ImportError:
        print(
            'PyInstaller is not installed: .venv/bin/pip install -e ".[packaging]"',
            file=sys.stderr,
        )
        return 2

    for artifact in (DIST / "EGT", DIST / "EGT.app"):
        if artifact.is_dir():
            shutil.rmtree(artifact)
    BUILD.mkdir(parents=True, exist_ok=True)

    command = [
        sys.executable,
        "-m",
        "PyInstaller",
        "--noconfirm",
        "--clean",
        "--log-level",
        "WARN",
        "--distpath",
        str(DIST),
        "--workpath",
        str(BUILD),
        str(SPEC),
    ]
    plugins = installed_plugin_targets()
    print("plugins:", ", ".join(f"{p.distribution}:{p.module}" for p in plugins) or "(none)")
    print("building:", " ".join(command))
    completed = subprocess.run(command, cwd=ROOT, check=False)
    if completed.returncode != 0:
        print(f"PyInstaller failed (exit {completed.returncode})", file=sys.stderr)
        return completed.returncode

    artifacts = [path for path in (DIST / "EGT.app", DIST / "EGT") if path.exists()]
    if not artifacts:
        print("PyInstaller reported success but produced no artifact", file=sys.stderr)
        return 1
    for artifact in artifacts:
        print(f"artifact: {artifact.relative_to(ROOT)}  ({_size(artifact)})")
    binary = (
        DIST / "EGT.app" / "Contents" / "MacOS" / "EGT"
        if sys.platform == "darwin"
        else DIST / "EGT" / ("EGT.exe" if sys.platform == "win32" else "EGT")
    )
    print(f"executable: {binary.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
