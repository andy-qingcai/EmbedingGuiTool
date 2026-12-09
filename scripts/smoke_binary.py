"""Smoke-test the frozen EGT build: offscreen, mock backends, no real ports.

    .venv/bin/python scripts/smoke_binary.py

Checks, in this order:

1. ``--version`` answers and exits 0;
2. ``--open crc`` starts: the entry-point-discovered tool is really inside the
   frozen bundle;
3. ``--demo`` runs all four tools on the simulated endpoints and exits 0,
   recording four serial sessions and one PPK2 npz under a temporary workspace.

``QT_QPA_PLATFORM=offscreen`` and temporary ``EGT_CONFIG_DIR`` keep it away
from the user's settings and screen; the demo itself implies ``EGT_MOCK=1``
and never opens a hardware port.
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"


def binary_path() -> Path:
    if sys.platform == "darwin":
        bundled = DIST / "EGT.app" / "Contents" / "MacOS" / "EGT"
        if bundled.exists():
            return bundled
    return DIST / "EGT" / ("EGT.exe" if sys.platform == "win32" else "EGT")


def base_env() -> dict[str, str]:
    return {
        **os.environ,
        "QT_QPA_PLATFORM": "offscreen",
        "EGT_EXIT_AFTER_MS": "1800",
    }


def run(binary: Path, args: list[str], *, env: dict[str, str], timeout: int = 120):
    print("run:", " ".join([str(binary), *args]))
    return subprocess.run(
        [str(binary), *args],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
        check=False,
    )


def main() -> int:
    binary = binary_path()
    if not binary.exists():
        print(f"no frozen build at {binary}; run scripts/build_binary.py first", file=sys.stderr)
        return 2

    version = run(binary, ["--version"], env=base_env())
    if version.returncode != 0:
        print(version.stderr[-2000:], file=sys.stderr)
        print("FAIL: --version did not exit 0", file=sys.stderr)
        return 1
    print("PASS version:", (version.stdout or version.stderr).strip().splitlines()[-1])

    with tempfile.TemporaryDirectory(prefix="egt-frozen-") as tmp:
        work = Path(tmp)
        crc = run(
            binary, ["--open", "crc"], env={**base_env(), "EGT_CONFIG_DIR": str(work / "cfg")}
        )
        if crc.returncode != 0 or "无法激活工具 crc" in crc.stderr:
            print(crc.stderr[-2000:], file=sys.stderr)
            print("FAIL: the entry-point-discovered crc tool is missing", file=sys.stderr)
            return 1
        print("PASS crc plugin discovered")

    with tempfile.TemporaryDirectory(prefix="egt-frozen-demo-") as tmp:
        work = Path(tmp)
        demo = run(
            binary,
            ["--demo", "--workspace", str(work)],
            env={**base_env(), "EGT_CONFIG_DIR": str(work / "cfg")},
        )
        text = demo.stdout + demo.stderr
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
        print(f"PASS demo: {len(logs)} serial sessions, {len(traces)} npz")
    print("frozen binary OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
