"""User-visible Chinese messages of the shared source adapters.

Only the sentences an adapter itself produces live here. A tool's own
vocabulary (a lost source, an empty file, an unavailable backend) stays in
that tool's ``messages`` module, which may re-export these to keep one text.
"""

from __future__ import annotations


def source_failed(name: str, reason: str) -> str:
    return f"数据源不可用：{name}：{reason}"


def serial_open_failed(endpoint: str, reason: str) -> str:
    return f"串口 {endpoint} 打开失败：{reason}"


def serial_port_busy(endpoint: str) -> str:
    return f"串口 {endpoint} 已被另一个会话占用"


def serial_capture_unavailable(endpoint: str, reason: str, *, tool_name: str) -> str:
    return (
        f"串口 {endpoint} 没有打开：它的落盘文件建不出来（{reason}）。"
        f"{tool_name}打开的会话和串口工具的会话一样默认落盘，请先检查落盘目录，"
        "或到串口工具里打开这个口再在这里选中它"
    )


def serial_endpoint_invalid(endpoint: str, reason: str) -> str:
    return f"串口地址无效：{endpoint}（{reason}）"


def serial_endpoint_required() -> str:
    return "串口地址不能为空"


def serial_endpoint_not_text(received: object) -> str:
    return f"串口地址必须是文本，收到 {received!r}"


def port_scan_failed(reason: str) -> str:
    return f"枚举串口失败：{reason}"


def file_not_found(name: str) -> str:
    return f"文件不存在：{name}"


def file_unreadable(name: str, reason: str) -> str:
    return f"无法读取文件 {name}：{reason}"


def file_too_large(name: str, size: int, limit: int) -> str:
    return (
        f"文件过大：{name} 有 {size / 1e6:.1f} MB，上限 {limit / 1e6:.0f} MB"
        "（请先截取需要分析的片段）"
    )


def not_a_file(name: str) -> str:
    return f"不是一个文件：{name}"
