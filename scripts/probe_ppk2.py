#!/usr/bin/env python
"""EGT PPK2 基础设施自检脚本（四态：PASS / SKIP / FAIL / WARN）。

只依赖基础设施层与契约（domain/application.ports），不 import 应用层。
* 没有硬件不算失败：真实设备检查输出 SKIP，脚本继续。
* 只有出现 FAIL 时脚本才以非零退出码结束。
* 默认路径**不打开任何真实端口**（只枚举）：open 会翻转 DTR、清输入缓冲，会让
  Arduino/ESP32 这类板子自动复位，所以每一个被打开的端口都必须是你点名要的。
* ``--discover`` 追加：真实设备发现——对 USB 描述符识别为 Nordic 设备的候选口
  （厂商含 Nordic / 产品名含 PPK2 / vid 0x1915）逐个 open 并发送 0x19 探测（读元数据）。
  注意 Nordic 自家的开发板（nRF52 DK / Dongle 等，同属 vid 0x1915）也算候选口。
  其它串口一律不打开；识别不出的 PPK2 用 ``--port`` 手动指定。
* ``--port X`` 指定命令口（可不经发现直接用）。``--connect`` 追加：连接 + 打印元数据。
  ``--measure N`` 追加：仅 AMPERE 模式读取 N 秒样本并统计字节数——**不上电 DUT、
  不设输出电压、不发 0x20 RESET**（RESET 会触发 USB 重枚举）。

用法::

    .venv/bin/python scripts/probe_ppk2.py                 # 只枚举，不打开任何端口
    .venv/bin/python scripts/probe_ppk2.py --discover      # 探测候选口（会打开它们）
    .venv/bin/python scripts/probe_ppk2.py --port /dev/cu.usbmodemXXXX --connect
    .venv/bin/python scripts/probe_ppk2.py --port /dev/cu.usbmodemXXXX --measure 1.0
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

_REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(_REPO / "src"))

import numpy as np  # noqa: E402

from egt.shared.paths import resolve_workspace_dir  # noqa: E402
from egt.tools.ppk2.application.dtos import SampleBatch  # noqa: E402
from egt.tools.ppk2.application.ports import GatewayError  # noqa: E402
from egt.tools.ppk2.domain.model import (  # noqa: E402
    SAMPLE_RATE_HZ,
    CaptureMeta,
    MeasurementMode,
)
from egt.tools.ppk2.infrastructure.gateway import Ppk2Gateway  # noqa: E402
from egt.tools.ppk2.infrastructure.mock_device import (  # noqa: E402
    MOCK_PORT_A,
    MockPortFactory,
    mock_candidate_ports,
)
from egt.tools.ppk2.infrastructure.npz_capture import (  # noqa: E402
    NpzCaptureRepository,
    read_capture,
)
from egt.tools.ppk2.infrastructure.pyserial_ports import (  # noqa: E402
    PySerialPortFactory,
    candidate_ports,
    other_usb_serial_ports,
)

PASS, SKIP, FAIL, WARN = "PASS", "SKIP", "FAIL", "WARN"


class Report:
    """Collects the four-state check results."""

    def __init__(self) -> None:
        self.checks: list[tuple[str, str, str]] = []

    def add(self, name: str, status: str, detail: str) -> None:
        self.checks.append((name, status, detail))

    @property
    def failed(self) -> bool:
        return any(status == FAIL for _, status, _ in self.checks)

    def print_table(self) -> None:
        width = max(len(name) for name, _, _ in self.checks)
        for name, status, detail in self.checks:
            print(f"{status:<5}  {name:<{width}}  {detail}")


def check_mock_gateway(report: Report) -> None:
    """Mock 设备 × 真实 gateway 全链路（纯离线）。"""
    try:
        factory = MockPortFactory.default_pair()
        gateway = Ppk2Gateway(factory=factory, candidates=mock_candidate_ports)
        found = gateway.discover()
        if found != [MOCK_PORT_A]:
            report.add("mock 全链路", FAIL, f"发现结果异常：{found}（期望 [{MOCK_PORT_A}]）")
            return
        gateway.open(MOCK_PORT_A)
        identity = gateway.identity
        if identity is None or identity.calibrated or identity.hw_code != 45299:
            report.add("mock 全链路", FAIL, f"元数据解析异常：{identity}")
            return
        gateway.set_mode(MeasurementMode.AMPERE)
        gateway.start_stream()
        deadline = time.monotonic() + 2.0
        total = 0
        while total < 40_000 and time.monotonic() < deadline:
            total += len(gateway.read_stream(16_384, 0.2))
        gateway.stop_stream()
        resting = len(gateway.read_stream(4096, 0.3))
        gateway.close()
        if total < 40_000:
            report.add("mock 全链路", FAIL, f"2 s 内只读到 {total} 字节（期望 >= 40000）")
            return
        if resting:
            report.add("mock 全链路", WARN, f"停止后仍有 {resting} 字节残留（在途缓冲）")
            return
        report.add("mock 全链路", PASS, f"发现/连接/元数据/启停流正常（读到 {total} 字节）")
    except (GatewayError, OSError) as exc:
        report.add("mock 全链路", FAIL, f"{type(exc).__name__}: {exc}")


def check_npz_roundtrip(report: Report) -> None:
    """npz 落盘往返（写入 sessions 目录，符合落盘公约）。"""
    try:
        import json
        from array import array

        workspace = resolve_workspace_dir()
        repo = NpzCaptureRepository(base_dir=workspace / "sessions")
        meta = CaptureMeta(
            capture_id="probe_roundtrip",
            mode="AMPERE",
            vdd_mv=5000,
            sample_rate=SAMPLE_RATE_HZ,
            n_samples=0,
            started_at=time.time(),
            duration_s=0.0,
            missed_samples=1,
            calibrated=False,
            hw_code=45299,
        )
        writer = repo.start(meta)
        currents = array("f", [1.5, float("nan"), 42.0, -0.25, 9.0])
        writer.append(SampleBatch(0, currents, bytes([0, 1, 0, 1, 0]), 1, 0))
        npz_path = writer.finalize()
        got_meta, got_currents, got_logic = read_capture(npz_path)
        ref = np.asarray(currents, dtype=np.float32)
        same_nan = (np.isnan(got_currents) == np.isnan(ref)).all()
        same_vals = (
            got_currents[~np.isnan(got_currents)] == ref[~np.isnan(ref)]
        ).all()
        if not (same_nan and same_vals and (got_logic == [0, 1, 0, 1, 0]).all()):
            report.add("npz 往返", FAIL, f"数组不一致：{got_currents} / {got_logic}")
            return
        if got_meta.n_samples != 5 or not got_meta.path.endswith(".npz"):
            report.add(
                "npz 往返", FAIL, f"meta 异常：n={got_meta.n_samples} path={got_meta.path}"
            )
            return
        with np.load(npz_path, allow_pickle=False) as z:
            if set(z.files) != {"meta", "current_ua", "logic"}:
                report.add("npz 往返", FAIL, f"键集合异常：{sorted(z.files)}")
                return
            CaptureMeta(**json.loads(str(z["meta"])))  # ppk2_mcp 兼容读法
        report.add("npz 往返", PASS, f"{npz_path}")
    except Exception as exc:  # noqa: BLE001 - any failure here is a real FAIL
        report.add("npz 往返", FAIL, f"{type(exc).__name__}: {exc}")


def check_real_discovery(report: Report, gateway: Ppk2Gateway) -> list[str]:
    """真实设备发现：逐个打开候选口、只发 0x19 探测，无硬件时 SKIP。

    Only reached with ``--discover``: probing opens every candidate port, and
    opening a port toggles its DTR lines - that needs the user's say-so.
    """
    try:
        found = gateway.discover()
    except GatewayError as exc:
        report.add("真实设备发现", FAIL, f"枚举/探测失败：{exc}")
        return []
    if not found:
        report.add("真实设备发现", SKIP, "候选口上无 PPK2 应答（无硬件时属正常）")
        return []
    report.add("真实设备发现", PASS, f"命令口：{', '.join(found)}")
    return found


def connect_and_report(report: Report, gateway: Ppk2Gateway, port: str) -> None:
    """连接并读取元数据：打开的是用户点名的端口，不发任何改变设备状态的命令。"""
    try:
        gateway.open(port)
    except GatewayError as exc:
        report.add(f"连接 {port}", FAIL, f"{exc}")
        return
    identity = gateway.identity
    cal = gateway.calibration
    if identity is None:
        report.add(f"连接 {port}", FAIL, "连接后无元数据")
        gateway.close()
        return
    print(f"  设备 HW={identity.hw_code} 校准={identity.calibrated} "
          f"VDD={identity.vdd_mv}mV mode={identity.firmware_mode}")
    print(f"  R0..R4 = {cal.r}")
    report.add(f"连接 {port}", PASS, "元数据已读取（详见上方输出）")


def measure_stream(report: Report, gateway: Ppk2Gateway, port: str, seconds: float) -> None:
    """仅 AMPERE 模式读取 N 秒样本，统计字节数。不碰 DUT 电源/电压/RESET。"""
    try:
        gateway.set_mode(MeasurementMode.AMPERE)
        gateway.start_stream()
        deadline = time.monotonic() + seconds
        total = 0
        while time.monotonic() < deadline:
            total += len(gateway.read_stream(16_384, 0.2))
        gateway.stop_stream()
        gateway.close()
    except GatewayError as exc:
        report.add(f"采样 {seconds}s", FAIL, f"{exc}")
        return
    words = total // 4
    rate = words / seconds if seconds else 0.0
    detail = f"{total} 字节 / {words} 词 ≈ {rate:.0f} Sa/s（标称 {SAMPLE_RATE_HZ:.0f}）"
    if total == 0:
        report.add(f"采样 {seconds}s", FAIL, "未收到任何采样字节")
    elif abs(rate - SAMPLE_RATE_HZ) > 0.25 * SAMPLE_RATE_HZ:
        report.add(f"采样 {seconds}s", WARN, f"{detail}（速率偏离，首字节延迟属已知现象）")
    else:
        report.add(f"采样 {seconds}s", PASS, detail)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="PPK2 基础设施自检（默认不打开任何真实端口）")
    parser.add_argument("--port", default="", help="显式指定真实命令口（可直接使用，不必先发现）")
    parser.add_argument(
        "--discover",
        action="store_true",
        help="执行真实设备发现：逐个打开候选口并向其发送 0x19 探测（open 会翻转候选口的 DTR）",
    )
    parser.add_argument("--connect", action="store_true", help="连接并打印元数据")
    parser.add_argument("--measure", type=float, default=0.0, metavar="SECONDS",
                        help="仅 AMPERE 模式读取 N 秒样本并统计字节数")
    args = parser.parse_args(argv)

    report = Report()
    print("== EGT PPK2 基础设施自检 ==")

    check_mock_gateway(report)
    check_npz_roundtrip(report)

    real = Ppk2Gateway(PySerialPortFactory(), candidates=candidate_ports)
    # Enumeration only from here on unless the user asked for more: comports()
    # reads USB descriptors and opens nothing.
    candidates = candidate_ports()
    print(
        "  候选口（USB 描述符识别为 Nordic 设备；仅 --discover 会打开它们）："
        f"{candidates or '无'}"
    )
    others = other_usb_serial_ports()
    if others:
        print("  其它 USB 串口（未打开；确认是 PPK2 后可用 --port 指定）：")
        for device, description in others:
            print(f"    {device}  {description}")

    found: list[str] = []
    if args.discover:
        found = check_real_discovery(report, real)
    else:
        report.add("真实设备发现", SKIP, "未指定 --discover，不打开任何真实端口（只枚举）")

    target = args.port or (found[0] if found else "")
    wants_connect = args.connect or args.measure > 0
    if wants_connect and target:
        connect_and_report(report, real, target)
        if args.measure > 0:
            measure_stream(report, real, target, args.measure)
    elif wants_connect:
        report.add(
            "真实设备连接",
            SKIP,
            "未指定 --port，也未用 --discover 找到 PPK2 命令口；不打开任何端口",
        )

    real.close()
    print("-" * 64)
    report.print_table()
    print("=" * 64)
    print("结论：", "FAIL（存在失败项）" if report.failed else "通过（无 FAIL）")
    return 1 if report.failed else 0


if __name__ == "__main__":
    sys.exit(main())
