"""User-visible Chinese messages of the heatmap application layer.

Callers do not build messages inline: everything the service publishes in a
snapshot's ``error`` or logs on the worker's behalf comes from here. The
adapter-level sentences are re-exported from the shared source vocabulary so
there is one text for them.
"""

from __future__ import annotations

from egt.shared.sources import messages as _source_messages
from egt.shared.sources.messages import (
    file_not_found,
    file_too_large,
    file_unreadable,
    not_a_file,
    port_scan_failed,
    serial_endpoint_invalid,
    serial_endpoint_not_text,
    serial_endpoint_required,
    serial_open_failed,
    serial_port_busy,
    source_failed,
)

__all__ = [
    "chunks_dropped",
    "file_empty",
    "file_not_found",
    "file_path_not_text",
    "file_path_required",
    "file_source_unavailable",
    "file_too_large",
    "file_unreadable",
    "not_a_file",
    "owned_session_close_failed",
    "port_scan_failed",
    "serial_capture_unavailable",
    "serial_endpoint_invalid",
    "serial_endpoint_not_text",
    "serial_endpoint_required",
    "serial_label_not_text",
    "serial_open_failed",
    "serial_port_busy",
    "serial_source_unavailable",
    "service_closed",
    "source_closed",
    "source_failed",
    "source_not_found",
    "worker_busy",
]


def source_not_found(source_id: str) -> str:
    return f"没有这个数据源：{source_id}（可能已关闭）"


def source_closed(name: str) -> str:
    return f"数据源已断开：{name}（已收到的帧保留，可继续查看）"


def owned_session_close_failed(name: str, reason: str) -> str:
    return f"关闭热图打开的串口会话失败：{name}：{reason}（可在串口工具里手动关闭）"


def serial_capture_unavailable(endpoint: str, reason: str) -> str:
    return _source_messages.serial_capture_unavailable(endpoint, reason, tool_name="热图")


def serial_label_not_text(received: object) -> str:
    return f"串口标签必须是文本，收到 {received!r}"


def serial_source_unavailable() -> str:
    return "热图工具没有可用的串口服务"


def file_empty(name: str) -> str:
    return f"文件是空的：{name}"


def file_path_required() -> str:
    return "文件路径不能为空"


def file_path_not_text(received: object) -> str:
    return f"文件路径必须是文本，收到 {received!r}"


def file_source_unavailable() -> str:
    return "热图工具没有可用的文件来源"


def chunks_dropped(count: int) -> str:
    return (
        f"数据到达过快，已丢弃 {count} 块原始数据：中间的帧丢失了"
        "（显示问题，不影响串口接收与落盘）"
    )


def worker_busy(waited_s: float) -> str:
    return f"退出时热图线程未在 {waited_s:g} 秒内结束，已放弃等待"


def service_closed() -> str:
    return "热图服务已关闭"
