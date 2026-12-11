#!/usr/bin/env python3
"""Small layer gate for the C++ tree.

The C++ project mirrors the Python architecture: a tool's domain/application
layers never include Qt Widgets or another tool's private headers, and
presentation does not own transports. This is intentionally a source scan (not
a compiler plugin) so it runs in CI without extra dependencies.
"""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
INCLUDE = re.compile(r'#include\s+[<"]([^>"]+)[>"]')
FORBIDDEN_FOR_PROCESSING = ("QWidget", "QApplication", "QtWidgets", "QMainWindow")
TRANSPORT_INCLUDES = ("QSerialPort", "QTcpSocket", "QTcpServer", "QUdpSocket")
ALLOWED_CROSS_TOOL = {
    ("autotest", "serial"): {"tools/serial/application/SerialApi.h"},
}


def tool_name(path: pathlib.Path) -> str | None:
    try:
        relative = path.relative_to(TOOLS)
    except ValueError:
        return None
    return relative.parts[0] if relative.parts else None


def main() -> int:
    problems: list[str] = []
    for path in sorted(ROOT.rglob("*")):
        if path.suffix not in {".h", ".hpp", ".cpp", ".cc"}:
            continue
        rel = path.relative_to(ROOT)
        text = path.read_text(encoding="utf-8", errors="replace")
        includes = INCLUDE.findall(text)
        owner = tool_name(path)
        layer = rel.parts[2] if owner and len(rel.parts) > 2 else ""
        for include in includes:
            if include.startswith("tools/"):
                target = include.split("/")[1]
                if owner and target != owner and layer != "tests":
                    allowed = ALLOWED_CROSS_TOOL.get((owner, target), set())
                    if include not in allowed:
                        problems.append(f"{rel}: {owner} imports another tool: {include}")
            if owner and include.startswith(("shell/", "app/")):
                problems.append(f"{rel}: tool imports the shell: {include}")
            if layer in {"domain", "application"} and any(
                token in include for token in FORBIDDEN_FOR_PROCESSING
            ):
                problems.append(f"{rel}: {layer} imports a Widgets header: {include}")
            if any(include == token or include.startswith(token + "/")
                   for token in TRANSPORT_INCLUDES):
                # Tests may spin up loopback fakes; production transports are
                # only allowed in an infrastructure layer.
                allowed = layer in {"infrastructure", "tests"} or rel.parts[0] == "tests"
                if not allowed:
                    problems.append(f"{rel}: transport include outside infrastructure: {include}")
        if rel.parts[0] == "platform" and any(i.startswith("tools/") for i in includes):
            problems.append(f"{rel}: platform imports a tool")
        # The kernel is the shared vocabulary (the source catalogue lives
        # there), so it must never learn about a tool.
        if rel.parts[0] == "core" and any(i.startswith("tools/") for i in includes):
            problems.append(f"{rel}: core imports a tool")
    if problems:
        print("\n".join(problems))
        return 1
    print("C++ layer check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
