"""Chinese user-facing messages of the firmware application layer."""

from __future__ import annotations


def path_not_text(value: object) -> str:
    return f"文件路径必须是字符串，收到 {type(value).__name__}"


def path_required() -> str:
    return "请先选择要分析的文件"


def service_closed() -> str:
    return "固件分析服务已关闭"


def load_failed(path: str, detail: str) -> str:
    return f"读取 {path} 失败：{detail}"
