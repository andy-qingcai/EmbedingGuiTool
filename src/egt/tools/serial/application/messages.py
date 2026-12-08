"""User-visible NOTICE texts of the serial tool (Chinese), centralised for i18n.

Every lifecycle notice the session runtime publishes goes through one function
here, so translators later only need to touch this module. Callers must not
build notice strings inline.
"""

from __future__ import annotations


def open_ok(endpoint: str, params: str) -> str:
    return f"已连接 {endpoint}（{params}）"


def open_failed(endpoint: str, reason: str) -> str:
    return f"打开失败：{endpoint}（{reason}）"


def read_failed(reason: str) -> str:
    return f"读取失败：{reason}"


def device_lost(reason: str) -> str:
    return f"设备已断开：{reason}"


def write_failed(reason: str) -> str:
    return f"写入失败：{reason}"


def send_dropped(count: int) -> str:
    """A queued send never reached the wire: the session left OPEN before the write."""
    return f"发送已取消：{count} 字节未写出（会话已不在打开状态）"


def internal_error(reason: str) -> str:
    return f"内部错误：{reason}"


def closed(endpoint: str) -> str:
    return f"已关闭 {endpoint}"


def capture_started(raw_path: str) -> str:
    return f"落盘已开始：{raw_path}"


def capture_stopped() -> str:
    return "落盘已停止"


def capture_failed(reason: str) -> str:
    return f"落盘失败，已自动停止（会话继续）：{reason}"


def framing_changed(mode: str) -> str:
    return f"分帧模式已切换为 {mode}"


def capture_unavailable() -> str:
    return "落盘不可用：未配置存储后端"
