#!/usr/bin/env python
"""EGT 串口基础设施自检脚本（真机/真实环境）。

四态协议：PASS / SKIP / FAIL / WARN。
* 没有硬件不算失败：相应检查输出 SKIP，脚本继续。
* 只有出现 FAIL 时脚本才以非零退出码结束。
* 不带 ``--port`` 时绝不打开任何真实设备（只枚举）；只有你用 ``--port`` 显式
  指定的端口才会被打开，且只做 打开 / 可选发送 / 短读。注意"打开"本身就会拉高
  DTR/RTS（可能复位部分开发板）——这是点名端口时要自己权衡的代价；除此之外
  不额外操作 DTR/RTS。

用法::

    .venv/bin/python scripts/probe_device.py
    .venv/bin/python scripts/probe_device.py --port /dev/cu.usbserial-1420 \\
        --baud 115200 --send IDN?\n
    .venv/bin/python scripts/probe_device.py --json
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

_REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(_REPO / "src"))

from egt.tools.serial.domain.config import SerialConfig  # noqa: E402
from egt.tools.serial.infrastructure.port_scanner import PySerialPortScanner  # noqa: E402
from egt.tools.serial.infrastructure.pty_pair import (  # noqa: E402
    PTY_AVAILABLE,
    PtyMasterTransportFactory,
    open_pty_pair,
)
from egt.tools.serial.infrastructure.pyserial_transport import (  # noqa: E402
    PySerialTransportFactory,
)
from egt.tools.serial.infrastructure.virtual import (  # noqa: E402
    PairTransportFactory,
    SimTransportFactory,
)

PASS, SKIP, FAIL, WARN = "PASS", "SKIP", "FAIL", "WARN"

_POLL_S = 0.5  # one bounded poll per check; no fixed sleeps, failures are real timeouts


class Report:
    """Collects the four-state check results."""

    def __init__(self) -> None:
        self.checks: list[dict[str, str]] = []

    def add(self, name: str, status: str, detail: str) -> None:
        self.checks.append({"name": name, "status": status, "detail": detail})

    @property
    def failed(self) -> bool:
        return any(check["status"] == FAIL for check in self.checks)

    def print_table(self) -> None:
        width = max(len(check["name"]) for check in self.checks)
        for check in self.checks:
            print(f"{check['status']:<5}  {check['name']:<{width}}  {check['detail']}")


def check_ports(report: Report) -> list[str]:
    """Enumerate OS ports and print them as a table."""
    try:
        ports = PySerialPortScanner().list_ports()
    except Exception as exc:  # noqa: BLE001 - report any enumeration failure
        report.add("端口枚举", FAIL, f"{type(exc).__name__}: {exc}")
        return []
    if not ports:
        report.add("端口枚举", WARN, "未发现任何串口端口（空结果，不是错误）")
        return []
    devices = [port.device for port in ports]
    print("  发现的端口：")
    for port in ports:
        print(f"    {port.device:<28} {port.kind.value:<9} {port.display_name}")
    report.add("端口枚举", PASS, f"{len(ports)} 个端口")
    return devices


def check_loop(report: Report) -> None:
    """loop:// 写入读回（经 PySerialTransport，走真实 pyserial URL 后端）。"""
    factory = PySerialTransportFactory()
    transport = factory.create(SerialConfig("loop://", read_timeout=_POLL_S))
    try:
        transport.open()
        payload = b"egt-loop-probe\r\n"
        transport.write(payload)
        got = transport.read(_POLL_S, 256)
        if got == payload:
            report.add("loop:// 回环", PASS, f"写 {len(payload)} 字节原样读回")
        else:
            report.add("loop:// 回环", FAIL, f"读回不符：{got!r}")
    except Exception as exc:  # noqa: BLE001
        report.add("loop:// 回环", FAIL, f"{type(exc).__name__}: {exc}")
    finally:
        transport.close()


def check_pair(report: Report) -> None:
    """pair:// A 写 B 读、B 写 A 读，且不回显。"""
    factory = PairTransportFactory()
    try:
        ta = factory.create(SerialConfig("pair://egt-probe#a"))
        tb = factory.create(SerialConfig("pair://egt-probe#b"))
        ta.open()
        tb.open()
        ta.write(b"a-to-b")
        tb.write(b"b-to-a")
        got_b = tb.read(_POLL_S, 256)
        got_a = ta.read(_POLL_S, 256)
        if got_b == b"a-to-b" and got_a == b"b-to-a":
            report.add("pair:// 对传", PASS, "双向各 6 字节，无回显")
        else:
            report.add("pair:// 对传", FAIL, f"A 侧读到 {got_a!r}，B 侧读到 {got_b!r}")
        ta.close()
        tb.close()
    except Exception as exc:  # noqa: BLE001
        report.add("pair:// 对传", FAIL, f"{type(exc).__name__}: {exc}")


def check_sim(report: Report) -> None:
    """sim://sensor 在注入真实时钟下 200 ms 出一行遥测。"""
    factory = SimTransportFactory()
    transport = factory.create(SerialConfig("sim://sensor"))
    try:
        transport.open()
        line = transport.read(_POLL_S, 256)  # first tick is due 200 ms after open
        if line.startswith(b"T=") and line.endswith(b"\n"):
            report.add("sim://sensor", PASS, f"首行遥测：{line!r}")
        else:
            report.add("sim://sensor", FAIL, f"首行异常：{line!r}")
        transport.close()
    except Exception as exc:  # noqa: BLE001
        report.add("sim://sensor", FAIL, f"{type(exc).__name__}: {exc}")


def check_pty(report: Report) -> None:
    """PTY 对：master 端点 <-> 从端设备名互写。非 POSIX 输出 SKIP。"""
    if not PTY_AVAILABLE:
        report.add("PTY 对", SKIP, "当前平台不是 POSIX，无 pty 可用")
        return
    try:
        pair = open_pty_pair()
        master = PtyMasterTransportFactory().create(SerialConfig(pair.master_endpoint))
        slave = PySerialTransportFactory().create(SerialConfig(pair.slave_device))
        master.open()
        slave.open()
        master.write(b"m>s")
        slave.write(b"s>m")
        got_slave = slave.read(_POLL_S, 256)
        got_master = master.read(_POLL_S, 256)
        if got_slave == b"m>s" and got_master == b"s>m":
            report.add("PTY 对", PASS, f"master={pair.master_endpoint} slave={pair.slave_device}")
        else:
            report.add("PTY 对", FAIL, f"从端读到 {got_slave!r}，主端读到 {got_master!r}")
        slave.close()
        master.close()  # tears the pair down
    except Exception as exc:  # noqa: BLE001
        report.add("PTY 对", FAIL, f"{type(exc).__name__}: {exc}")


def check_real_port(report: Report, port: str, baud: int, send: str | None) -> None:
    """Open the USER-EXPLICITLY-specified port for a non-destructive check."""
    config = SerialConfig(port, baudrate=baud, read_timeout=_POLL_S)
    transport = PySerialTransportFactory().create(config)
    try:
        transport.open()
    except Exception as exc:  # noqa: BLE001 - includes "device busy / permission denied"
        report.add(f"真机 {port}", FAIL, f"无法打开：{exc}")
        return
    try:
        detail = f"已打开 @ {baud}（注意：pyserial 打开时会拉高 DTR/RTS，可能复位部分开发板）"
        if send is not None:
            payload = send.encode("utf-8")
            transport.write(payload)
            detail += f"，已发送 {len(payload)} 字节"
        got = transport.read(_POLL_S, 256)
        detail += f"，短读 {len(got)} 字节"
        report.add(f"真机 {port}", PASS, detail)
        if got:
            print(f"  收到（repr）: {got!r}")
    except Exception as exc:  # noqa: BLE001
        report.add(f"真机 {port}", FAIL, f"{type(exc).__name__}: {exc}")
    finally:
        transport.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="EGT 串口基础设施自检（PASS/SKIP/FAIL/WARN）")
    parser.add_argument("--port", help="显式指定要自检的真实串口设备（不指定则不碰任何真机端口）")
    parser.add_argument("--baud", type=int, default=115200, help="真机自检波特率（默认 115200）")
    parser.add_argument("--send", help="可选：向真机发送的 UTF-8 文本（原样字节）")
    parser.add_argument("--json", action="store_true", help="以 JSON 输出结果")
    args = parser.parse_args(argv)

    print("EGT 串口基础设施自检")
    print("=" * 60)
    report = Report()

    devices = check_ports(report)
    check_loop(report)
    check_pair(report)
    check_sim(report)
    check_pty(report)

    if args.port:
        if args.port not in devices:
            report.add(
                f"真机 {args.port}",
                WARN,
                "该设备不在枚举结果中（可能已拔出或被系统隐藏），仍将尝试打开",
            )
        check_real_port(report, args.port, args.baud, args.send)
    else:
        report.add("真机端口", SKIP, "未指定 --port，跳过真实硬件检查（绝不擅自打开系统端口）")

    print("-" * 60)
    report.print_table()
    if args.json:
        payload = {"ok": not report.failed, "checks": report.checks}
        print(json.dumps(payload, ensure_ascii=False, indent=2))
    return 1 if report.failed else 0


if __name__ == "__main__":
    sys.exit(main())
