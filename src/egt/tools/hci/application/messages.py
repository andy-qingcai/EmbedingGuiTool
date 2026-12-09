"""User-visible Chinese messages of the HCI-log application layer.

Everything the service puts into a snapshot's ``error`` or logs on the
worker's behalf comes from here; the display never builds these sentences.
"""

from __future__ import annotations

__all__ = [
    "file_empty",
    "file_not_found",
    "file_path_not_text",
    "file_path_required",
    "file_too_large",
    "file_unreadable",
    "filter_direction_unknown",
    "filter_kind_unknown",
    "filter_not_text",
    "filter_text_too_long",
    "not_a_file",
    "service_closed",
    "worker_busy",
    "worker_failed",
]


def file_path_required() -> str:
    return "日志文件路径不能为空"


def file_path_not_text(received: object) -> str:
    return f"日志文件路径必须是文本，收到 {received!r}"


def file_not_found(path: str) -> str:
    return f"找不到日志文件：{path}"


def not_a_file(path: str) -> str:
    return f"不是普通文件（可能是目录）：{path}"


def file_unreadable(path: str) -> str:
    return f"无法读取日志文件：{path}"


def file_empty(path: str) -> str:
    return f"日志文件是空的：{path}"


def file_too_large(path: str, size: int, limit: int) -> str:
    return f"日志文件太大：{path}（{size} 字节，上限 {limit} 字节）"


def filter_not_text(received: object) -> str:
    return f"筛选文字必须是文本，收到 {received!r}"


def filter_text_too_long(length: int, limit: int) -> str:
    return f"筛选文字太长：{length} 个字符（上限 {limit}）"


def filter_kind_unknown(kind: object) -> str:
    return f"不认识的包类型筛选值：{kind!r}"


def filter_direction_unknown(direction: object) -> str:
    return f"不认识的方向筛选值：{direction!r}"


def service_closed() -> str:
    return "HCI 日志服务已关闭"


def worker_busy(waited_s: float) -> str:
    return f"退出时 HCI 日志线程未在 {waited_s:g} 秒内结束，已放弃等待"


def worker_failed(reason: str) -> str:
    return f"HCI 日志处理失败：{reason}"
