"""User-visible texts of the PPK2 tool (Chinese), centralised for i18n.

Every error / notice string the application publishes to the display goes
through one function here, so translators later only need to touch this
module. Callers must not build these strings inline.
"""

from __future__ import annotations


def open_failed(port: str, reason: str) -> str:
    return f"打开失败：{port}（{reason}）"


def command_failed(action: str, reason: str) -> str:
    return f"{action}失败：{reason}"


def read_failed(reason: str) -> str:
    return f"读取采样流失败：{reason}"


def device_lost(reason: str) -> str:
    return f"设备已断开：{reason}"


def internal_error(reason: str) -> str:
    return f"内部错误：{reason}"


def capture_failed(reason: str) -> str:
    return f"落盘失败，已自动停止落盘（测量继续）：{reason}"


def capture_start_failed(reason: str) -> str:
    return f"落盘创建失败，测量未开始：{reason}"


def service_closed() -> str:
    return "PPK2 服务已关闭，无法再执行该操作"


def connect_wrong_state(state: str) -> str:
    return f"当前状态为 {state}，无法连接（仅断开或错误状态可连接）"


def config_wrong_state(action: str, state: str) -> str:
    return f"设备未连接，无法{action}（当前状态：{state}，需先连接）"


def vdd_wrong_state(state: str) -> str:
    return f"当前状态为 {state}，无法修改 VDD（需已连接或测量中）"


def stop_wrong_state() -> str:
    return "当前没有进行中的测量，无法停止"


def mode_required() -> str:
    return "未设置测量模式：请先选择电流表 (AMPERE) 或源表 (SOURCE)"


def source_voltage_required() -> str:
    return "SOURCE 模式需先设置输出电压（800-5000 mV）"


def dut_power_needs_confirmation() -> str:
    return "DUT 上电属硬件供电操作：需要 confirmed=True（界面应先向用户确认端口与电压）"


def power_off_unconfirmed(reason: str) -> str:
    """A requested DUT power-off never reached the probe."""
    return f"断电命令未能送达 PPK2（{reason}）；被测设备可能仍带电，请重新连接后断电"


def source_voltage_needs_confirmation(millivolts: int) -> str:
    return (
        f"DUT 已上电，带电修改输出电压到 {millivolts} mV："
        "需要 confirmed=True（界面应先向用户确认）"
    )


def resistor_range_invalid(rng: object) -> str:
    return f"量程取值非法：{rng!r}（应为 None 或 0-4）"


def discover_timeout() -> str:
    return "设备发现超时：工作线程未在时限内应答"


def discover_failed(reason: str) -> str:
    return f"设备发现失败：{reason}"


def discover_while_measuring() -> str:
    """Discovery asked for while a measurement is streaming."""
    return "测量进行中，无法刷新设备列表：设备发现会占用采样线程（请先停止测量再刷新）"


def capture_unavailable() -> str:
    return "落盘不可用：未配置存储后端，无法开始测量"


def shutdown_capture_unfinished(waited_s: float) -> str:
    """``shutdown`` stopped waiting while the capture's npz was still being written."""
    return (
        f"退出时采集未完结（已等待 {waited_s:g} 秒）。进程退出后中转文件（.ppk2spool）"
        "仍保留在 sessions/ppk2_* 目录下：样本还在（定长记录，格式见文档），"
        "但没有生成 npz，原型也没有提供恢复命令"
    )


def shutdown_worker_busy(waited_s: float) -> str:
    """``shutdown`` stopped waiting before the worker reached the close."""
    return (
        f"PPK2 工作线程在 {waited_s:g} 秒内未结束；它将作为守护线程随进程退出，"
        "设备可能仍处于连接状态"
    )
