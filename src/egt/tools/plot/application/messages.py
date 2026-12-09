"""User-visible Chinese messages of the plot application layer.

Callers do not build messages inline: everything the service publishes in a
snapshot's ``error`` or logs on the worker's behalf comes from here.
"""

from __future__ import annotations


def source_not_found(source_id: str) -> str:
    return f"没有这个数据源：{source_id}（可能已关闭）"


def source_closed(name: str) -> str:
    return f"数据源已断开：{name}（已收到的数据保留，可继续查看）"


def source_failed(name: str, reason: str) -> str:
    return f"数据源不可用：{name}：{reason}"


def serial_open_failed(endpoint: str, reason: str) -> str:
    return f"串口 {endpoint} 打开失败：{reason}"


def serial_port_busy(endpoint: str) -> str:
    return f"串口 {endpoint} 已被另一个会话占用"


def serial_endpoint_invalid(endpoint: str, reason: str) -> str:
    return f"串口地址无效：{endpoint}（{reason}）"


def port_scan_failed(reason: str) -> str:
    return f"枚举串口失败：{reason}"


def encoding_unknown(name: str) -> str:
    return f"未知的文本编码：{name}"


def file_not_found(name: str) -> str:
    return f"文件不存在：{name}"


def file_unreadable(name: str, reason: str) -> str:
    return f"无法读取文件 {name}：{reason}"


def file_too_large(name: str, size: int, limit: int) -> str:
    return (
        f"文件过大：{name} 有 {size / 1e6:.1f} MB，上限 {limit / 1e6:.0f} MB"
        "（请先截取需要分析的片段）"
    )


def file_empty(name: str) -> str:
    return f"文件是空的：{name}"


def not_a_file(name: str) -> str:
    return f"不是一个文件：{name}"


def chunks_dropped(count: int) -> str:
    return (
        f"数据到达过快，已丢弃 {count} 块原始数据：曲线在丢弃处断开"
        "（显示问题，不影响串口接收与落盘）"
    )


def worker_busy(waited_s: float) -> str:
    return f"退出时绘图线程未在 {waited_s:g} 秒内结束，已放弃等待"
