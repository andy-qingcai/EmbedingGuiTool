"""Smoke-test a frozen EGT build: offscreen, mock backends, no real ports.

    .venv/bin/python scripts/smoke_binary.py                     # auto-detect
    .venv/bin/python scripts/smoke_binary.py --backend nuitka
    .venv/bin/python scripts/smoke_binary.py --binary path/to/EGT

Checks, in this order:

1. ``--version`` answers and exits 0;
2. ``--open crc`` starts: the entry-point-discovered tool is inside the bundle
   (verified in the log file, because a windowed build has no stderr);
3. ``--demo`` runs all four tools on the simulated endpoints and exits 0,
   recording four serial sessions, one PPK2 npz and a non-empty log file.

``QT_QPA_PLATFORM=offscreen``, ``EGT_MOCK=1`` and temporary ``EGT_CONFIG_DIR`` /
``EGT_LOG_DIR`` / workspace keep it away from the user's settings, logs, screen
and hardware; no step can open a real port.

A frozen windowed app (Windows ``console=False``) prints nowhere; every check
therefore treats empty console output as normal and relies on exit codes,
written files, or the log file.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def pyinstaller_binary() -> Path:
    dist = ROOT / "dist"
    if sys.platform == "darwin":
        bundled = dist / "EGT.app" / "Contents" / "MacOS" / "EGT"
        if bundled.exists():
            return bundled
    return dist / "EGT" / ("EGT.exe" if sys.platform == "win32" else "EGT")


def nuitka_binary() -> Path:
    dist = ROOT / "dist-nuitka"
    for pattern in ("*.app/Contents/MacOS/*", "*.dist/EGT", "*.dist/EGT.exe", "EGT", "EGT.exe"):
        for candidate in sorted(dist.glob(pattern)):
            if candidate.is_file():
                return candidate
    return dist / "EGT"


def binary_path(backend: str | None = None) -> Path:
    if backend == "nuitka":
        return nuitka_binary()
    packaged = pyinstaller_binary()
    if backend == "pyinstaller" or packaged.exists():
        return packaged
    return nuitka_binary()


def base_env() -> dict[str, str]:
    return {
        **os.environ,
        "QT_QPA_PLATFORM": "offscreen",
        "EGT_MOCK": "1",
        "EGT_EXIT_AFTER_MS": "1800",
    }


def run(binary: Path, args: list[str], *, env: dict[str, str], timeout: int = 180):
    print("run:", " ".join([str(binary), *args]))
    return subprocess.run(
        [str(binary), *args],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
        check=False,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--backend", choices=("pyinstaller", "nuitka"), default=None)
    parser.add_argument("--binary", type=Path, default=None, help="use this executable")
    args = parser.parse_args(argv)

    binary = args.binary or binary_path(args.backend)
    if not binary.exists():
        print(f"no frozen build at {binary}; run a build script first", file=sys.stderr)
        return 2
    print("binary:", binary)

    version = run(binary, ["--version"], env=base_env())
    if version.returncode != 0:
        print((version.stderr or "")[-2000:], file=sys.stderr)
        print("FAIL: --version did not exit 0", file=sys.stderr)
        return 1
    reported = (version.stdout or version.stderr or "").strip()
    print("PASS version:", reported.splitlines()[-1] if reported else "(no console output)")

    with tempfile.TemporaryDirectory(prefix="egt-frozen-") as tmp:
        work = Path(tmp)
        crc = run(
            binary,
            ["--open", "crc", "--workspace", str(work)],
            env={
                **base_env(),
                "EGT_CONFIG_DIR": str(work / "cfg"),
                "EGT_LOG_DIR": str(work / "logs"),
            },
        )
        crc_log = work / "logs" / "egt.log"
        crc_text = (
            crc_log.read_text(encoding="utf-8", errors="replace") if crc_log.is_file() else ""
        )
        if (
            crc.returncode != 0
            or "无法激活工具 crc" in (crc.stderr or "")
            or "已激活工具 crc" not in crc_text
        ):
            print((crc.stderr or crc_text or "")[-2000:], file=sys.stderr)
            print("FAIL: the entry-point-discovered crc tool is missing", file=sys.stderr)
            return 1
        print("PASS crc plugin discovered")

    with tempfile.TemporaryDirectory(prefix="egt-frozen-demo-") as tmp:
        work = Path(tmp)
        demo = run(
            binary,
            ["--demo", "--workspace", str(work)],
            env={
                **base_env(),
                "EGT_CONFIG_DIR": str(work / "cfg"),
                "EGT_LOG_DIR": str(work / "logs"),
            },
        )
        text = (demo.stdout or "") + (demo.stderr or "")
        if demo.returncode != 0 or "启动失败" in text:
            print(text[-3000:], file=sys.stderr)
            print("FAIL: the demo did not run", file=sys.stderr)
            return 1
        logs = list((work / "sessions").glob("serial_*/*.log"))
        traces = list((work / "sessions").glob("ppk2_*/*.npz"))
        if len(logs) != 4 or len(traces) != 1:
            print(text[-2000:], file=sys.stderr)
            print(f"FAIL: expected 4 serial logs and 1 npz, got {len(logs)} and {len(traces)}")
            return 1
        log_file = work / "logs" / "egt.log"
        if not log_file.is_file() or log_file.stat().st_size == 0:
            print("FAIL: the frozen app wrote no log file", file=sys.stderr)
            return 1
        print(f"PASS demo: {len(logs)} serial sessions, {len(traces)} npz, log file written")
    print("frozen binary OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
